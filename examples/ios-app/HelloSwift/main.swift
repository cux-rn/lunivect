// The smallest application for iOS that does something, in Swift. HelloC/main.c is the same in C; docs/guides/09-ios-app.md goes through
// both of them.
// SPDX-License-Identifier: MIT
import Foundation
import Lunivect

/// Most functions of Lunivect give a result code. In Swift an error is easier to pass on.
struct LunivectError: Error {
    let code: LnvResult
}

func check(_ code: LnvResult) throws {
    if code != 0 { throw LunivectError(code: code) }
}

/// A title, a field for a name, a button and the answer.
final class Page {
    private let ui: OpaquePointer
    private let nameField: LnvNode
    private let answer: LnvNode

    init(_ ui: OpaquePointer) throws {
        func node(_ widget: LnvWidgetClassId) throws -> LnvNode {
            var made = LnvNode()
            try check(lnv_node_create(ui, widget, &made))
            return made
        }
        // A widget has to be registered before it is made. Those that are not do not come into the program.
        try check(lnv_ui_register_widget_column(ui))
        try check(lnv_ui_register_widget_text(ui))
        try check(lnv_ui_register_widget_text_field(ui))
        try check(lnv_ui_register_widget_button(ui))

        let column = try node(LNV_WIDGET_COLUMN)
        let title = try node(LNV_WIDGET_TEXT)
        let button = try node(LNV_WIDGET_BUTTON)
        self.ui = ui
        nameField = try node(LNV_WIDGET_TEXT_FIELD)
        answer = try node(LNV_WIDGET_TEXT)

        var around = lnv_value_thickness(lnv_thickness_all(24))
        lnv_node_set(ui, column, LNV_PROP_PADDING, &around)
        lnv_node_set_float(ui, column, LNV_PROP_GAP, 16)
        lnv_node_set_string(ui, title, LNV_PROP_TEXT, "Lunivect in Swift")
        lnv_node_set_float(ui, title, LNV_PROP_FONT_SIZE, 28)
        lnv_node_set_string(ui, nameField, LNV_PROP_PLACEHOLDER, "Your name")
        lnv_node_set_string(ui, button, LNV_PROP_TEXT, "Say hello")

        // C calls the closure, so it cannot hold `self`. The last but one argument is given back to it as `user` instead.
        // passRetained keeps the page until the application ends.
        try check(lnv_node_on(ui, button, LNV_UI_EVENT_CLICK, 0, { _, _, user in
            Unmanaged<Page>.fromOpaque(user!).takeUnretainedValue().sayHello()
        }, Unmanaged.passRetained(self).toOpaque(), nil))

        for child in [title, nameField, button, answer] {
            try check(lnv_node_append(ui, column, child))
        }
        try check(lnv_node_append(ui, lnv_ui_root(ui), column))
    }

    private func sayHello() {
        let name = lnv_node_get_string(ui, nameField, LNV_PROP_TEXT, nil).map { String(cString: $0) } ?? ""
        lnv_node_set_string(ui, answer, LNV_PROP_TEXT, "Hello, \(name.isEmpty ? "world" : name)!")
    }
}

func createApp(_ outApp: UnsafeMutablePointer<OpaquePointer?>?) throws {
    var context: OpaquePointer?
    var window: OpaquePointer?
    var app = lnv_app_desc_default()
    var win = lnv_window_desc_default()
    try check(lnv_context_create(nil, &context))
    try check(lnv_app_create(context, &app, outApp))
    win.ui = true                           // the window draws an interface by itself
    try check(lnv_window_create(outApp?.pointee, &win, &window))
    if let ui = lnv_window_ui(window) { _ = try Page(ui) }
}

// Called once, when the application comes to the front for the first time.
let result = lnv_ios_main(CommandLine.argc, CommandLine.unsafeArgv, { _, outApp in
    do {
        try createApp(outApp)
        return 0
    } catch let error as LunivectError {
        return error.code
    } catch {
        return -1
    }
}, nil, nil)
exit(result == 0 ? 0 : 1)
