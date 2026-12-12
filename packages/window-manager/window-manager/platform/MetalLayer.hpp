#pragma once

#include <filesystem>
#include <optional>

struct FileDialogOptions;
struct GLFWwindow;

void* glfwMetalLayer(GLFWwindow* window);
void wmStartSystemMove(GLFWwindow* window);
std::optional<std::filesystem::path> glfwShowFileDialog(GLFWwindow* window, const FileDialogOptions& options,
                                                        bool save);
