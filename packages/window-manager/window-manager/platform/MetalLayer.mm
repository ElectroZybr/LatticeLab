#include "MetalLayer.hpp"
#include "../WindowAPI.hpp"
#define GLFW_EXPOSE_NATIVE_COCOA
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>
#import <Cocoa/Cocoa.h>
#import <QuartzCore/CAMetalLayer.h>

void* glfwMetalLayer(GLFWwindow* window) {
    NSWindow* nsWindow = glfwGetCocoaWindow(window);
    NSView* view = nsWindow ? [nsWindow contentView] : nil;
    if (!view) return nullptr;
    CAMetalLayer* layer = [CAMetalLayer layer];
    [view setWantsLayer:YES];
    [view setLayer:layer];
    return (__bridge void*)layer;
}

void wmStartSystemMove(GLFWwindow* window) {
    NSWindow* nsWindow = window ? glfwGetCocoaWindow(window) : nil;
    if (NSEvent* event = [NSApp currentEvent]; nsWindow && event) [nsWindow performWindowDragWithEvent:event];
}

std::optional<std::filesystem::path> glfwShowFileDialog(GLFWwindow*, const FileDialogOptions& opt, bool save) {
    NSSavePanel* panel = save ? [NSSavePanel savePanel] : [NSOpenPanel openPanel];
    if (!save) [static_cast<NSOpenPanel*>(panel) setCanChooseDirectories:NO];
    if (!opt.title.empty()) [panel setTitle:@(opt.title.c_str())];
    if (!opt.defaultPath.empty()) {
        std::error_code ec;
        const bool isDir = std::filesystem::is_directory(opt.defaultPath, ec);
        if (auto dir = isDir ? opt.defaultPath : opt.defaultPath.parent_path(); !dir.empty())
            [panel setDirectoryURL:[NSURL fileURLWithPath:@(dir.c_str())]];
        if (save && !isDir && !opt.defaultPath.filename().empty())
            [panel setNameFieldStringValue:@(opt.defaultPath.filename().c_str())];
    }
    NSMutableArray<NSString*>* exts = [NSMutableArray array];
    for (const auto& f : opt.filters) {
        const auto pos = f.find_last_of('.');
        const std::string ext = pos != std::string::npos ? f.substr(pos + 1) : f;
        if (!ext.empty() && ext != "*") [exts addObject:@(ext.c_str())];
    }
    if ([exts count] > 0) [(id)panel performSelector:@selector(setAllowedFileTypes:) withObject:exts];
    if ([panel runModal] != NSModalResponseOK || ![[panel URL] path]) return std::nullopt;
    return std::filesystem::path([[[panel URL] path] UTF8String]);
}
