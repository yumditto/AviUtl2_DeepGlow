"""疑似 GPU (emu_d3d.py) が記録したパスを、CPU 上の Vulkan (Mesa の lavapipe) で本当に動かして絵を出す。

emu_d3d.py は「GPU に出す指示」が同じかしか比べられない。パスの組み方を変える軽量化では指示が変わるので、
ここで実際の画素を出して、元の版と同じ絵になるかを比べる。

- シェーダは、その .auf2 が D3DCompile に渡した文をそのまま glslang で SPIR-V にする (版ごとのシェーダを使う)
- 本体の画像・レイヤー・画像ファイルの中身は、ここで作る試験用の絵 (make_image)
- 範囲外の読み出しは 0 (D3D11 と同じ。VK_EXT_robustness2)。サンプラは 1.4.0 と同じ線形 / 補間なし、範囲外は透明
- 実機の GPU とは補間の細かな丸めなどが違うので、絵の「同じ / 違う」を比べる道具であって、実機の画素そのものではない

使い方は README.md。要るもの: apt install mesa-vulkan-drivers glslang-tools、pip install vulkan numpy
"""
import os, sys, struct, subprocess, tempfile, hashlib, zlib
import numpy as np
import vulkan as vk
from vulkan import ffi

SRV_COUNT = 14
B_T, B_S, B_U, B_B = 0, 16, 32, 48  # glslang の --stb/--ssb/--sib/--sub の移し先
ENTRIES = ['cs_prefilter', 'cs_down', 'cs_warp', 'cs_upcombine', 'cs_shine', 'cs_composite']
FMT = vk.VK_FORMAT_R16G16B16A16_SFLOAT
# DXGI の形式 → Vulkan (1.5.0 の FFT は R32G32B32A32_FLOAT)
FMTS = {35: vk.VK_FORMAT_R16G16_UNORM, 10: vk.VK_FORMAT_R16G16B16A16_SFLOAT, 2: vk.VK_FORMAT_R32G32B32A32_SFLOAT}
CACHE = os.path.join(tempfile.gettempdir(), 'lumina_replay_spv')


MAX_TEXELS = int(os.environ.get('REPLAY_MAX_TEXELS', 60_000_000))  # 8 バイト/画素で約 0.5 GB


class TooBig(Exception):
    pass


# D3D11 の線形補間は、画素の中の位置を 8 bit (1/256) に丸めてから混ぜる (D3D11_SUBTEXEL_FRACTIONAL_BIT_COUNT)。
# lavapipe は丸めないので、画素の中心をちょうど読んでもわずかに隣と混ざる。D3D に近づけるため、
# 線形補間の読み出し (SampleLevel(lin_border, uv, 0)) を、位置を 1/256 に丸めて 4 画素を混ぜる関数に置き換える
# (REPLAY_SAMPLER=native で置き換えない)
_D3D_SAMPLE = '''
float4 d3d_ld(Texture2D<float4> t, int2 q, uint w, uint h) {
    return (q.x < 0 || q.y < 0 || q.x >= (int)w || q.y >= (int)h) ? float4(0.0, 0.0, 0.0, 0.0) : t.Load(int3(q, 0));
}
float4 d3d_lin(Texture2D<float4> t, float2 uv) {
    uint w, h;
    t.GetDimensions(w, h);
    float2 p = uv * float2(w, h) - 0.5;
    float2 i = floor(p);
    float2 f = round((p - i) * 256.0) / 256.0;
    int2 q = int2(i);
    float4 a = d3d_ld(t, q, w, h), b = d3d_ld(t, q + int2(1, 0), w, h);
    float4 c = d3d_ld(t, q + int2(0, 1), w, h), d = d3d_ld(t, q + int2(1, 1), w, h);
    float4 top = (f.x == 0.0) ? a : ((f.x == 1.0) ? b : a * (1.0 - f.x) + b * f.x);
    float4 bot = (f.x == 0.0) ? c : ((f.x == 1.0) ? d : c * (1.0 - f.x) + d * f.x);
    return (f.y == 0.0) ? top : ((f.y == 1.0) ? bot : top * (1.0 - f.y) + bot * f.y);
}
'''


def d3d_sampling(hlsl: bytes) -> bytes:
    import re
    s = hlsl.decode('utf-8')
    n_all = s.count('.SampleLevel(lin_border,')
    s2, n = re.subn(r'(\w+)\.SampleLevel\(lin_border, (.*?), 0\)', r'd3d_lin(\1, \2)', s)
    if n != n_all:
        raise RuntimeError(f'SampleLevel の置き換えが合わない {n} / {n_all}')
    # 関数は cbuffer・テクスチャの宣言のあと (最初の関数の前) に入れる。iris.hlsl (1.5.0) は cbuffer の直後
    if 'bool in_rect' in s2: k = s2.index('bool in_rect')
    elif 'float2 layer_uv' in s2: k = s2.index('float2 layer_uv')
    else: k = s2.index('};', s2.index('cbuffer')) + 2
    return (s2[:k] + _D3D_SAMPLE + s2[k:]).encode('utf-8')


def compile_spirv(hlsl: bytes, entries=ENTRIES):
    if os.environ.get('REPLAY_SAMPLER') != 'native' and b'SampleLevel(lin_border,' in hlsl:
        hlsl = d3d_sampling(hlsl)
    key = hashlib.sha256(hlsl).hexdigest()[:16]
    d = os.path.join(CACHE, key)
    os.makedirs(d, exist_ok=True)
    src = os.path.join(d, 'glow.hlsl')
    # 同時に何本も動かしたとき、書きかけのファイルを別の 1 本が読まないように、自分だけの名前で書いてから置き換える
    mine = f'.{os.getpid()}'
    if not os.path.exists(src):
        with open(src + mine, 'wb') as f: f.write(hlsl)
        os.replace(src + mine, src)
    out = {}
    for e in entries:
        spv = os.path.join(d, e + '.spv')
        if not os.path.exists(spv):
            r = subprocess.run(['glslangValidator', '-D', '-V', '-S', 'comp', '-e', e, '--source-entrypoint', e, '--hlsl-offsets',
                                '--nsf', '--stb', 'comp', str(B_T), '--ssb', 'comp', str(B_S), '--sib', 'comp', str(B_U),
                                '--suavb', 'comp', str(B_U), '--sub', 'comp', str(B_B), '-o', spv + mine, src], capture_output=True, text=True)
            if r.returncode != 0:
                raise RuntimeError(f'glslang {e}: {r.stdout}{r.stderr}')
            os.replace(spv + mine, spv)
        out[e] = open(spv, 'rb').read()
    return out


class Vk:
    """lavapipe の上で、作業用テクスチャ・パス・コピーを順に流すだけの最小の実行器"""

    def __init__(self):
        app = vk.VkApplicationInfo(sType=vk.VK_STRUCTURE_TYPE_APPLICATION_INFO, pApplicationName='lumina-replay',
                                   apiVersion=vk.VK_MAKE_VERSION(1, 2, 0))
        self.inst = vk.vkCreateInstance(vk.VkInstanceCreateInfo(sType=vk.VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                                                pApplicationInfo=app), None)
        pds = vk.vkEnumeratePhysicalDevices(self.inst)
        self.pd = next(p for p in pds if 'llvmpipe' in vk.vkGetPhysicalDeviceProperties(p).deviceName)
        fams = vk.vkGetPhysicalDeviceQueueFamilyProperties(self.pd)
        self.qf = next(i for i, f in enumerate(fams) if f.queueFlags & vk.VK_QUEUE_COMPUTE_BIT)
        rob = vk.VkPhysicalDeviceRobustness2FeaturesEXT(sType=vk.VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT,
                                                        robustImageAccess2=vk.VK_TRUE, robustBufferAccess2=vk.VK_TRUE)
        feats = vk.VkPhysicalDeviceFeatures(robustBufferAccess=vk.VK_TRUE, shaderStorageImageReadWithoutFormat=vk.VK_TRUE,
                                            shaderStorageImageWriteWithoutFormat=vk.VK_TRUE)
        f2 = vk.VkPhysicalDeviceFeatures2(sType=vk.VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, pNext=rob, features=feats)
        qci = vk.VkDeviceQueueCreateInfo(sType=vk.VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, queueFamilyIndex=self.qf,
                                         queueCount=1, pQueuePriorities=[1.0])
        self.dev = vk.vkCreateDevice(self.pd, vk.VkDeviceCreateInfo(sType=vk.VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, pNext=f2,
                                                                     queueCreateInfoCount=1, pQueueCreateInfos=[qci],
                                                                     ppEnabledExtensionNames=['VK_EXT_robustness2']), None)
        self.q = vk.vkGetDeviceQueue(self.dev, self.qf, 0)
        self.memprops = vk.vkGetPhysicalDeviceMemoryProperties(self.pd)
        self.pool = vk.vkCreateCommandPool(self.dev, vk.VkCommandPoolCreateInfo(
            sType=vk.VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, queueFamilyIndex=self.qf,
            flags=vk.VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT), None)
        binds = [vk.VkDescriptorSetLayoutBinding(binding=B_T + i, descriptorType=vk.VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                                 descriptorCount=1, stageFlags=vk.VK_SHADER_STAGE_COMPUTE_BIT) for i in range(SRV_COUNT)]
        binds += [vk.VkDescriptorSetLayoutBinding(binding=B_S + i, descriptorType=vk.VK_DESCRIPTOR_TYPE_SAMPLER,
                                                  descriptorCount=1, stageFlags=vk.VK_SHADER_STAGE_COMPUTE_BIT) for i in range(2)]
        binds += [vk.VkDescriptorSetLayoutBinding(binding=B_U + i, descriptorType=vk.VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                                  descriptorCount=1, stageFlags=vk.VK_SHADER_STAGE_COMPUTE_BIT) for i in range(2)]
        binds += [vk.VkDescriptorSetLayoutBinding(binding=B_B, descriptorType=vk.VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                                  descriptorCount=1, stageFlags=vk.VK_SHADER_STAGE_COMPUTE_BIT)]
        self.dsl = vk.vkCreateDescriptorSetLayout(self.dev, vk.VkDescriptorSetLayoutCreateInfo(
            sType=vk.VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, bindingCount=len(binds), pBindings=binds), None)
        self.pl = vk.vkCreatePipelineLayout(self.dev, vk.VkPipelineLayoutCreateInfo(
            sType=vk.VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, setLayoutCount=1, pSetLayouts=[self.dsl]), None)

        def sampler(f, mip):
            return vk.vkCreateSampler(self.dev, vk.VkSamplerCreateInfo(
                sType=vk.VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, magFilter=f, minFilter=f, mipmapMode=mip,
                addressModeU=vk.VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, addressModeV=vk.VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
                addressModeW=vk.VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER, maxLod=1000.0,
                borderColor=vk.VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK), None)
        self.samplers = [sampler(vk.VK_FILTER_LINEAR, vk.VK_SAMPLER_MIPMAP_MODE_LINEAR),
                         sampler(vk.VK_FILTER_NEAREST, vk.VK_SAMPLER_MIPMAP_MODE_NEAREST)]
        self.pipes = {}
        self.garbage = []

    def memtype(self, bits, want):
        for i in range(self.memprops.memoryTypeCount):
            if bits & (1 << i) and (self.memprops.memoryTypes[i].propertyFlags & want) == want:
                return i
        raise RuntimeError('no memory type')

    def pipelines(self, spirv):
        key = id(spirv)
        if key not in self.pipes:
            ps = {}
            for e, code in spirv.items():
                mod = vk.vkCreateShaderModule(self.dev, vk.VkShaderModuleCreateInfo(
                    sType=vk.VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, codeSize=len(code), pCode=code), None)
                st = vk.VkPipelineShaderStageCreateInfo(sType=vk.VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                                                        stage=vk.VK_SHADER_STAGE_COMPUTE_BIT, module=mod, pName=e)
                ps[e] = vk.vkCreateComputePipelines(self.dev, None, 1, [vk.VkComputePipelineCreateInfo(
                    sType=vk.VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, stage=st, layout=self.pl)], None)[0]
            self.pipes[key] = (spirv, ps)
        return self.pipes[key][1]

    def buffer(self, size, usage):
        b = vk.vkCreateBuffer(self.dev, vk.VkBufferCreateInfo(sType=vk.VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, size=size,
                                                              usage=usage, sharingMode=vk.VK_SHARING_MODE_EXCLUSIVE), None)
        req = vk.vkGetBufferMemoryRequirements(self.dev, b)
        m = vk.vkAllocateMemory(self.dev, vk.VkMemoryAllocateInfo(
            sType=vk.VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, allocationSize=req.size,
            memoryTypeIndex=self.memtype(req.memoryTypeBits, vk.VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | vk.VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)), None)
        vk.vkBindBufferMemory(self.dev, b, m, 0)
        self.garbage.append(('buf', b, m))
        return b, m

    def image(self, w, h, fmt=FMT):
        img = vk.vkCreateImage(self.dev, vk.VkImageCreateInfo(
            sType=vk.VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, imageType=vk.VK_IMAGE_TYPE_2D, format=fmt,
            extent=vk.VkExtent3D(width=w, height=h, depth=1), mipLevels=1, arrayLayers=1, samples=vk.VK_SAMPLE_COUNT_1_BIT,
            tiling=vk.VK_IMAGE_TILING_OPTIMAL,
            usage=vk.VK_IMAGE_USAGE_SAMPLED_BIT | vk.VK_IMAGE_USAGE_STORAGE_BIT | vk.VK_IMAGE_USAGE_TRANSFER_SRC_BIT | vk.VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            sharingMode=vk.VK_SHARING_MODE_EXCLUSIVE, initialLayout=vk.VK_IMAGE_LAYOUT_UNDEFINED), None)
        req = vk.vkGetImageMemoryRequirements(self.dev, img)
        m = vk.vkAllocateMemory(self.dev, vk.VkMemoryAllocateInfo(
            sType=vk.VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, allocationSize=req.size,
            memoryTypeIndex=self.memtype(req.memoryTypeBits, 0)), None)
        vk.vkBindImageMemory(self.dev, img, m, 0)
        view = vk.vkCreateImageView(self.dev, vk.VkImageViewCreateInfo(
            sType=vk.VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, image=img, viewType=vk.VK_IMAGE_VIEW_TYPE_2D, format=fmt,
            subresourceRange=vk.VkImageSubresourceRange(aspectMask=vk.VK_IMAGE_ASPECT_COLOR_BIT, levelCount=1, layerCount=1)), None)
        self.garbage.append(('img', img, m, view))
        return {'img': img, 'view': view, 'w': w, 'h': h, 'fmt': fmt}

    def free_all(self):
        for g in self.garbage:
            if g[0] == 'buf':
                vk.vkDestroyBuffer(self.dev, g[1], None); vk.vkFreeMemory(self.dev, g[2], None)
            else:
                vk.vkDestroyImageView(self.dev, g[3], None); vk.vkDestroyImage(self.dev, g[1], None); vk.vkFreeMemory(self.dev, g[2], None)
        self.garbage = []


_VK = None


def vkctx():
    global _VK
    if _VK is None: _VK = Vk()
    return _VK


def make_image(role, w, h, seed=1, opaque=None):
    """試験用の絵 (sRGB の値・乗算済みα、R16G16B16A16_FLOAT)。明るい点・文字のような線・色のついた円・なめらかな階調"""
    rng = np.random.default_rng(seed + (zlib.crc32(role.encode()) & 0xffff))
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    rgb = np.zeros((h, w, 3), np.float32); a = np.zeros((h, w), np.float32)
    if opaque is None: opaque = role == 'src' and getattr(make_image, 'opaque_src', False)
    if opaque:
        rgb[:] = np.stack([0.08 + 0.1 * x / w, 0.06 + 0.05 * y / h, 0.12 * np.ones_like(x)], -1); a[:] = 1
    for _ in range(6):  # 円
        cx, cy, r = rng.uniform(0, w), rng.uniform(0, h), rng.uniform(4, max(6, min(w, h) / 6))
        col = rng.uniform(0.2, 1.0, 3)
        m = np.clip(r - np.hypot(x - cx, y - cy) + 0.5, 0, 1)
        rgb = rgb * (1 - m[..., None]) + col * m[..., None]; a = a * (1 - m) + m
    for _ in range(5):  # 文字のような細い線
        x0, y0 = rng.uniform(0, w), rng.uniform(0, h); L = rng.uniform(1, max(2.0, w / 3)); th = rng.uniform(0, np.pi)
        d = np.abs((x - x0) * np.sin(th) - (y - y0) * np.cos(th)); t = (x - x0) * np.cos(th) + (y - y0) * np.sin(th)
        m = np.clip(1.5 - d, 0, 1) * ((t > 0) & (t < L))
        rgb = rgb * (1 - m[..., None]) + 1.0 * m[..., None]; a = a * (1 - m) + m
    for _ in range(12):  # 明るい点
        px, py = int(rng.uniform(0, w)), int(rng.uniform(0, h))
        rgb[py, px] = 1.0; a[py, px] = 1.0
    out = np.concatenate([rgb * a[..., None], a[..., None]], -1)  # 乗算済み
    return out.astype(np.float16)


def replay(emu, content=None, read=None, upto=None):
    """emu.run_frame(...) を tracing=True で動かしたあとに呼ぶ。出力の画像 (h, w, 4) の float32 を返す。
    upto: 記録の先頭からこの数だけ流す (途中の作業用テクスチャを read で読むとき。1.5.0)"""
    trace = emu.trace if upto is None else emu.trace[:upto]
    content = content or (lambda role, w, h: make_image(role, w, h))
    v = vkctx()
    spirv = getattr(emu, '_spirv', None)
    if spirv is None or set(getattr(emu, 'entry_src', {})) - set(spirv):
        spirv = dict(compile_spirv(emu.hlsl))
        # 1.5.0: glow.hlsl 以外のシェーダ (iris.hlsl) は、その文で本体が作った入口だけ
        by_src = {}
        for e, src in getattr(emu, 'entry_src', {}).items():
            if e not in spirv: by_src.setdefault(src, []).append(e)
        for src, es in by_src.items(): spirv.update(compile_spirv(src, es))
        emu._spirv = spirv
    pipes = v.pipelines(spirv)
    images = {}
    uploads = []

    def img_of(h):
        if h not in images:
            o = emu.objs[h]
            fmt = FMTS.get(o['desc'][4], FMT) if o.get('desc') else FMT
            images[h] = v.image(o['w'], o['h'], fmt)
            role = o.get('role')
            if o.get('data') is not None and not role:  # UpdateSubresource で入れた画像 (1.8.0 の形の表)
                uploads.append((images[h], np.frombuffer(o['data'], np.uint16)))
                return images[h]
            if role and (role == 'src' or role.startswith('res:')):
                uploads.append((images[h], content(role, o['w'], o['h'])))
            else:
                uploads.append((images[h], None))
        return images[h]

    out_h = emu.cur_img if read is None else read
    for ev in trace:
        if ev['op'] == 'dispatch':
            for t in list(ev['srv'].values()) + list(ev['uav'].values()): img_of(t)
        elif ev['op'] in ('copy', 'copyregion'):
            img_of(ev['src']); img_of(ev['dst'])
        elif ev['op'] == 'clear':
            img_of(ev['dst'])
    out_img = img_of(out_h)
    texels = sum(im['w'] * im['h'] * (2 if im['fmt'] != FMT else 1) for im in images.values())
    if texels > MAX_TEXELS:
        v.free_all()
        raise TooBig(f'{texels / 1e6:.0f} M texels')
    dummy = v.image(1, 1); uploads.append((dummy, None))

    nd = sum(1 for e in trace if e['op'] == 'dispatch')
    dpool = vk.vkCreateDescriptorPool(v.dev, vk.VkDescriptorPoolCreateInfo(
        sType=vk.VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, maxSets=max(nd, 1),
        poolSizeCount=4, pPoolSizes=[
            vk.VkDescriptorPoolSize(type=vk.VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, descriptorCount=max(nd, 1) * SRV_COUNT),
            vk.VkDescriptorPoolSize(type=vk.VK_DESCRIPTOR_TYPE_SAMPLER, descriptorCount=max(nd, 1) * 2),
            vk.VkDescriptorPoolSize(type=vk.VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, descriptorCount=max(nd, 1) * 2),
            vk.VkDescriptorPoolSize(type=vk.VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, descriptorCount=max(nd, 1))]), None)
    CB = 4096  # 絞りの定数は 1.10.0 から 2320 バイト (1.5.1 は 1184)
    ubuf, umem = v.buffer(max(nd, 1) * CB, vk.VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT)
    up = vk.vkMapMemory(v.dev, umem, 0, max(nd, 1) * CB, 0)
    staging = []
    for im, data in uploads:
        if data is not None:
            b, m = v.buffer(data.nbytes, vk.VK_BUFFER_USAGE_TRANSFER_SRC_BIT)
            p = vk.vkMapMemory(v.dev, m, 0, data.nbytes, 0)
            ffi.memmove(p, np.ascontiguousarray(data).tobytes(), data.nbytes)
            vk.vkUnmapMemory(v.dev, m)
            staging.append((im, b))
    wide = out_img['fmt'] == vk.VK_FORMAT_R32G32B32A32_SFLOAT  # FFT の途中の画像 (1.10.0)
    rb_size = out_img['w'] * out_img['h'] * (16 if wide else 8)
    rbuf, rmem = v.buffer(rb_size, vk.VK_BUFFER_USAGE_TRANSFER_DST_BIT)

    cmd = vk.vkAllocateCommandBuffers(v.dev, vk.VkCommandBufferAllocateInfo(
        sType=vk.VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, commandPool=v.pool,
        level=vk.VK_COMMAND_BUFFER_LEVEL_PRIMARY, commandBufferCount=1))[0]
    vk.vkBeginCommandBuffer(cmd, vk.VkCommandBufferBeginInfo(sType=vk.VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
                                                             flags=vk.VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT))
    rng = vk.VkImageSubresourceRange(aspectMask=vk.VK_IMAGE_ASPECT_COLOR_BIT, levelCount=1, layerCount=1)
    layers = vk.VkImageSubresourceLayers(aspectMask=vk.VK_IMAGE_ASPECT_COLOR_BIT, layerCount=1)
    to_general = [vk.VkImageMemoryBarrier(sType=vk.VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, srcAccessMask=0,
                                          dstAccessMask=vk.VK_ACCESS_TRANSFER_WRITE_BIT, oldLayout=vk.VK_IMAGE_LAYOUT_UNDEFINED,
                                          newLayout=vk.VK_IMAGE_LAYOUT_GENERAL, srcQueueFamilyIndex=vk.VK_QUEUE_FAMILY_IGNORED,
                                          dstQueueFamilyIndex=vk.VK_QUEUE_FAMILY_IGNORED, image=im['img'], subresourceRange=rng)
                  for im, _ in uploads]
    vk.vkCmdPipelineBarrier(cmd, vk.VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, vk.VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, None, 0, None,
                            len(to_general), to_general)
    # 作業用の初めの中身。本物は決まっていない (前のフレームの残り) ので、既定は NaN で埋めて、
    # 書いていない所を読んだら出力に NaN が出るようにする (REPLAY_INIT=zero で 0)。本体の画像はこのあと上書きする
    init = [0.0] * 4 if os.environ.get('REPLAY_INIT') == 'zero' else [float('nan')] * 4
    for im, _ in uploads:
        vk.vkCmdClearColorImage(cmd, im['img'], vk.VK_IMAGE_LAYOUT_GENERAL,
                                vk.VkClearColorValue(float32=[0.0] * 4 if im is dummy else init), 1, [rng])  # null の代わりは 0
    full = lambda: vk.VkMemoryBarrier(sType=vk.VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                                      srcAccessMask=vk.VK_ACCESS_SHADER_WRITE_BIT | vk.VK_ACCESS_TRANSFER_WRITE_BIT,
                                      dstAccessMask=vk.VK_ACCESS_SHADER_READ_BIT | vk.VK_ACCESS_SHADER_WRITE_BIT |
                                      vk.VK_ACCESS_TRANSFER_READ_BIT | vk.VK_ACCESS_TRANSFER_WRITE_BIT)
    allst = vk.VK_PIPELINE_STAGE_TRANSFER_BIT | vk.VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
    vk.vkCmdPipelineBarrier(cmd, allst, allst, 0, 1, [full()], 0, None, 0, None)
    for im, b in staging:
        vk.vkCmdCopyBufferToImage(cmd, b, im['img'], vk.VK_IMAGE_LAYOUT_GENERAL, 1, [vk.VkBufferImageCopy(
            imageSubresource=layers, imageExtent=vk.VkExtent3D(width=im['w'], height=im['h'], depth=1))])
    vk.vkCmdPipelineBarrier(cmd, allst, allst, 0, 1, [full()], 0, None, 0, None)

    sets = vk.vkAllocateDescriptorSets(v.dev, vk.VkDescriptorSetAllocateInfo(
        sType=vk.VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, descriptorPool=dpool, descriptorSetCount=nd,
        pSetLayouts=[v.dsl] * nd)) if nd else []
    k = 0
    for ev in trace:
        if ev['op'] == 'dispatch':
            n_cb = min(max(960, (len(ev['cb']) + 15) // 16 * 16), CB)  # 1.4.0 は 960 バイト、S16 から 976 バイト
            cb = ev['cb'] + b'\0' * (n_cb - len(ev['cb']))
            up[k * CB:k * CB + n_cb] = cb[:n_cb]
            ds = sets[k]
            writes = []
            for i in range(SRV_COUNT):
                t = ev['srv'].get(i)
                im = images[t] if t else dummy
                writes.append(vk.VkWriteDescriptorSet(sType=vk.VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, dstSet=ds, dstBinding=B_T + i,
                                                      descriptorCount=1, descriptorType=vk.VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,
                                                      pImageInfo=[vk.VkDescriptorImageInfo(imageView=im['view'], imageLayout=vk.VK_IMAGE_LAYOUT_GENERAL)]))
            for i in range(2):
                writes.append(vk.VkWriteDescriptorSet(sType=vk.VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, dstSet=ds, dstBinding=B_S + i,
                                                      descriptorCount=1, descriptorType=vk.VK_DESCRIPTOR_TYPE_SAMPLER,
                                                      pImageInfo=[vk.VkDescriptorImageInfo(sampler=v.samplers[i])]))
                t = ev['uav'].get(i)
                im = images[t] if t else dummy
                writes.append(vk.VkWriteDescriptorSet(sType=vk.VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, dstSet=ds, dstBinding=B_U + i,
                                                      descriptorCount=1, descriptorType=vk.VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                                      pImageInfo=[vk.VkDescriptorImageInfo(imageView=im['view'], imageLayout=vk.VK_IMAGE_LAYOUT_GENERAL)]))
            writes.append(vk.VkWriteDescriptorSet(sType=vk.VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, dstSet=ds, dstBinding=B_B,
                                                  descriptorCount=1, descriptorType=vk.VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                                                  pBufferInfo=[vk.VkDescriptorBufferInfo(buffer=ubuf, offset=k * CB, range=n_cb)]))
            vk.vkUpdateDescriptorSets(v.dev, len(writes), writes, 0, None)
            vk.vkCmdBindPipeline(cmd, vk.VK_PIPELINE_BIND_POINT_COMPUTE, pipes[ev['cs']])
            vk.vkCmdBindDescriptorSets(cmd, vk.VK_PIPELINE_BIND_POINT_COMPUTE, v.pl, 0, 1, [ds], 0, None)
            vk.vkCmdDispatch(cmd, *ev['groups'])
            k += 1
        elif ev['op'] in ('copy', 'copyregion'):
            s, d = images[ev['src']], images[ev['dst']]
            if ev['op'] == 'copy' or not ev.get('box'):
                x0, y0, x1, y1 = 0, 0, min(s['w'], d['w']), min(s['h'], d['h'])
            else:
                x0, y0, _, x1, y1, _ = ev['box']
            dx, dy = (ev['dstxy'] if ev['op'] == 'copyregion' else (0, 0))
            vk.vkCmdCopyImage(cmd, s['img'], vk.VK_IMAGE_LAYOUT_GENERAL, d['img'], vk.VK_IMAGE_LAYOUT_GENERAL, 1, [vk.VkImageCopy(
                srcSubresource=layers, srcOffset=vk.VkOffset3D(x=x0, y=y0, z=0), dstSubresource=layers,
                dstOffset=vk.VkOffset3D(x=dx, y=dy, z=0), extent=vk.VkExtent3D(width=x1 - x0, height=y1 - y0, depth=1))])
        elif ev['op'] == 'clear':
            vk.vkCmdClearColorImage(cmd, images[ev['dst']]['img'], vk.VK_IMAGE_LAYOUT_GENERAL,
                                    vk.VkClearColorValue(float32=[float(x) for x in ev['value']]), 1, [rng])
        vk.vkCmdPipelineBarrier(cmd, allst, allst, 0, 1, [full()], 0, None, 0, None)
    vk.vkCmdCopyImageToBuffer(cmd, out_img['img'], vk.VK_IMAGE_LAYOUT_GENERAL, rbuf, 1, [vk.VkBufferImageCopy(
        imageSubresource=layers, imageExtent=vk.VkExtent3D(width=out_img['w'], height=out_img['h'], depth=1))])
    vk.vkEndCommandBuffer(cmd)
    fence = vk.vkCreateFence(v.dev, vk.VkFenceCreateInfo(sType=vk.VK_STRUCTURE_TYPE_FENCE_CREATE_INFO), None)
    vk.vkQueueSubmit(v.q, 1, [vk.VkSubmitInfo(sType=vk.VK_STRUCTURE_TYPE_SUBMIT_INFO, commandBufferCount=1, pCommandBuffers=[cmd])], fence)
    vk.vkWaitForFences(v.dev, 1, [fence], vk.VK_TRUE, 10 ** 12)
    vk.vkDestroyFence(v.dev, fence, None)
    vk.vkUnmapMemory(v.dev, umem)
    p = vk.vkMapMemory(v.dev, rmem, 0, rb_size, 0)
    out = np.frombuffer(bytes(p[0:rb_size]), np.float32 if wide else np.float16).reshape(out_img['h'], out_img['w'], 4).astype(np.float32)
    vk.vkUnmapMemory(v.dev, rmem)
    vk.vkFreeCommandBuffers(v.dev, v.pool, 1, [cmd])
    vk.vkDestroyDescriptorPool(v.dev, dpool, None)
    v.free_all()
    return out


def attach(emu, content=None):
    """プラグインが、シェーダで書いた画像を CPU に読むとき (1.9.0 のレイヤーの形の絞り) に、ここまでの記録を動かして中身を渡す。
    emu.tracing = True で使う"""
    emu.gpu_read = lambda h: replay(emu, content=content, read=h)


def save_png(path, img):
    """sRGB の値・乗算済みαの画像を、黒の上に置いた 8bit PNG にする (見本用)"""
    rgb = np.clip(img[..., :3], 0, 1)
    b = (rgb * 255 + 0.5).astype(np.uint8)
    h, w = b.shape[:2]
    raw = b''.join(b'\0' + b[y].tobytes() for y in range(h))
    def chunk(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                           chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))


if __name__ == '__main__':
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from emu_d3d import Emu
    e = Emu(sys.argv[1]); e.init(); e.tracing = True
    e.run_frame({}, w=320, h=180)
    img = replay(e)
    print(img.shape, float(img[..., :3].max()), float(img[..., 3].mean()))
    save_png('/tmp/replay_test.png', img)
