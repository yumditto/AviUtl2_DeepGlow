add_executable(deepglow_tests main.cpp test_plan.cpp test_half.cpp test_glow_plan.cpp test_mask.cpp test_color.cpp test_color_space.cpp test_effects.cpp test_presets.cpp test_pool_policy.cpp test_iris.cpp test_iris_shape.cpp test_margin.cpp test_user_preset.cpp)
target_link_libraries(deepglow_tests PRIVATE deepglow::core)
deepglow_configure_target(deepglow_tests)
add_test(NAME deepglow_tests COMMAND deepglow_tests)
