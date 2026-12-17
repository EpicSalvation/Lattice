// Headless tests for the adapters' pure input-translation tables. The rendering side
// needs a GPU and is verified manually with the demo (plan prerequisite H5).

#include "ImGuiAdapter.h"
#include "RmlUiAdapter.h"

#include <imgui.h>
#include <gtest/gtest.h>

using namespace lattice::ui;

TEST(ImGuiMapping, LettersDigitsAndFunctionKeysAreContiguous) {
    EXPECT_EQ(glfwKeyToImGuiKey(65), ImGuiKey_A);   // GLFW_KEY_A
    EXPECT_EQ(glfwKeyToImGuiKey(90), ImGuiKey_Z);
    EXPECT_EQ(glfwKeyToImGuiKey(48), ImGuiKey_0);
    EXPECT_EQ(glfwKeyToImGuiKey(290), ImGuiKey_F1);
    EXPECT_EQ(glfwKeyToImGuiKey(301), ImGuiKey_F12);
}
TEST(ImGuiMapping, NavigationAndEditingKeys) {
    EXPECT_EQ(glfwKeyToImGuiKey(256), ImGuiKey_Escape);
    EXPECT_EQ(glfwKeyToImGuiKey(257), ImGuiKey_Enter);
    EXPECT_EQ(glfwKeyToImGuiKey(259), ImGuiKey_Backspace);
    EXPECT_EQ(glfwKeyToImGuiKey(265), ImGuiKey_UpArrow);
    EXPECT_EQ(glfwKeyToImGuiKey(340), ImGuiKey_LeftShift);
}
TEST(ImGuiMapping, UnknownKeyIsNone) {
    EXPECT_EQ(glfwKeyToImGuiKey(-1), ImGuiKey_None);
    EXPECT_EQ(glfwKeyToImGuiKey(9999), ImGuiKey_None);
}

TEST(RmlMapping, LettersDigitsAndSpecialKeys) {
    EXPECT_EQ(glfwKeyToRmlKey(65), static_cast<int>(Rml::Input::KI_A));
    EXPECT_EQ(glfwKeyToRmlKey(90), static_cast<int>(Rml::Input::KI_Z));
    EXPECT_EQ(glfwKeyToRmlKey(48), static_cast<int>(Rml::Input::KI_0));
    EXPECT_EQ(glfwKeyToRmlKey(257), static_cast<int>(Rml::Input::KI_RETURN));
    EXPECT_EQ(glfwKeyToRmlKey(259), static_cast<int>(Rml::Input::KI_BACK));
}
TEST(RmlMapping, UnknownKeyIsUnknown) {
    EXPECT_EQ(glfwKeyToRmlKey(-1), static_cast<int>(Rml::Input::KI_UNKNOWN));
}
TEST(RmlMapping, ModifierBitsTranslate) {
    EXPECT_EQ(glfwModsToRmlMods(0), 0);
    EXPECT_EQ(glfwModsToRmlMods(1), static_cast<int>(Rml::Input::KM_SHIFT));
    EXPECT_EQ(glfwModsToRmlMods(2 | 4), static_cast<int>(Rml::Input::KM_CTRL | Rml::Input::KM_ALT));
    EXPECT_EQ(glfwModsToRmlMods(8), static_cast<int>(Rml::Input::KM_META));
}
