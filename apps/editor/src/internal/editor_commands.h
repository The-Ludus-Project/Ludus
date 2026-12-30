#pragma once

// Editor shell command catalogue (private editor header, not installed).
//
// Each descriptor names one stable command ID, its menu label, a short toolbar
// label, an optional portable shortcut and a tooltip. MainWindow creates exactly
// one QAction per descriptor and adds that same action to menus and toolbars, so
// capability gates, shortcuts and checked state agree everywhere. Descriptors are
// presentation metadata only; the document or controller operation behind a
// command still validates at dispatch. See
// docs/architecture/editor-gui-systems.md#commands-and-property-presentation.

#include <ludus/foundation/base/types.h>

#include <ludus/foundation/containers/static_array.hpp>

#include <QtGlobal>

QT_BEGIN_NAMESPACE
class QAction;
class QObject;
QT_END_NAMESPACE

namespace ludus::editor
{
/// Presentation metadata for one shell command.
struct EditorCommand final
{
    /// Stable ID; also the QAction objectName that tests and automation find.
    const char* Id;
    /// Menu label, with an `&` mnemonic.
    const char* Text;
    /// Short toolbar label; empty uses Text without its mnemonic.
    const char* ToolbarText;
    /// Portable QKeySequence text (for example "Ctrl+F7"); empty for none.
    const char* Shortcut;
    /// Tooltip and status tip; the shortcut is appended when present.
    const char* Help;
    /// True for a toggle such as Live Preview.
    bool IsCheckable;
};

// Render-graph commands act on the open render-graph document.
inline constexpr EditorCommand RENDER_GRAPH_NEW_COMMAND
{
    .Id = "renderGraph.new",
    .Text = "New Render &Graph...",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Create an editable render graph and its shaders in this project's graphs folder.",
    .IsCheckable = false,
};
inline constexpr EditorCommand RENDER_GRAPH_OPEN_COMMAND
{
    .Id = "renderGraph.open",
    .Text = "Open Render G&raph...",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Open a root .lurender.json in this project as the render-graph document.",
    .IsCheckable = false,
};
inline constexpr EditorCommand RENDER_GRAPH_REMOVE_UNUSED_SHADERS_COMMAND
{
    .Id = "renderGraph.removeUnusedShaders",
    .Text = "Remove &Unused Shaders",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Remove unused programs across the graph package; preserve shared and included sources. Save publishes the "
            "undoable draft edit.",
    .IsCheckable = false,
};
inline constexpr EditorCommand RENDER_GRAPH_VALIDATE_COMMAND
{
    .Id = "renderGraph.validate",
    .Text = "&Validate Render Graph",
    .ToolbarText = "Validate",
    .Shortcut = "Ctrl+F7",
    .Help = "Validate the render-graph draft and show its serial plan; saved files are unchanged.",
    .IsCheckable = false,
};
inline constexpr EditorCommand RENDER_GRAPH_BUILD_COMMAND
{
    .Id = "renderGraph.build",
    .Text = "Compile Render &Graph Shaders",
    .ToolbarText = "Compile Shaders",
    .Shortcut = "F7",
    .Help = "Compile the render-graph draft's shaders into the project's out/render-graph tree. The game's code "
            "is not built; Build Game does that.",
    .IsCheckable = false,
};
inline constexpr EditorCommand RENDER_GRAPH_BUILD_PREVIEW_COMMAND
{
    .Id = "renderGraph.buildPreview",
    .Text = "Build Render Graph and &Preview",
    .ToolbarText = "Build && Preview",
    .Shortcut = "Shift+F7",
    .Help = "Rebuild and cook the render-graph draft, then preview it on the World viewport device.",
    .IsCheckable = false,
};
inline constexpr EditorCommand RENDER_GRAPH_LIVE_PREVIEW_COMMAND
{
    .Id = "renderGraph.livePreview",
    .Text = "&Live Render Graph Preview",
    .ToolbarText = "Live Preview",
    .Shortcut = "Ctrl+Shift+F7",
    .Help = "Update the preview after graph or shader saves and when shader typing pauses; keep the last working "
            "preview on failure.",
    .IsCheckable = true,
};
inline constexpr EditorCommand RENDER_GRAPH_COOK_COMMAND
{
    .Id = "renderGraph.cook",
    .Text = "&Cook Render Graph Runtime",
    .ToolbarText = "Cook",
    .Shortcut = "",
    .Help = "Cook the last published render-graph build into a runtime generation.",
    .IsCheckable = false,
};
inline constexpr EditorCommand RENDER_GRAPH_CANCEL_COMMAND
{
    .Id = "renderGraph.cancel",
    .Text = "Cance&l Render Graph Job",
    .ToolbarText = "Cancel",
    .Shortcut = "Ctrl+Break",
    .Help = "Stop the running render-graph validation, build, cook or graph creation and turn Live Preview off.",
    .IsCheckable = false,
};

inline constexpr EditorCommand PROFILING_RECORD_COMMAND
{
    .Id = "profiling.record",
    .Text = "Record &Profiling",
    .ToolbarText = "Record Profiling",
    // Ctrl+Alt+F9 in every keymap profile and focus context (shortcut resolution
    // decided 2026-11-03), so F9 is free to toggle a breakpoint in a code editor.
    .Shortcut = "Ctrl+Alt+F9",
    .Help = "Record or stop editor CPU scopes, viewport GPU durations, or both in a Perfetto trace.",
    .IsCheckable = true,
};
inline constexpr EditorCommand PROFILING_CAPTURE_FRAME_COMMAND
{
    .Id = "profiling.captureFrame",
    .Text = "Capture GPU &Frame",
    .ToolbarText = "Capture Frame",
    .Shortcut = "",
    .Help = "Capture the next GPU frame of the selected target for Xcode or RenderDoc.",
    .IsCheckable = false,
};
inline constexpr EditorCommand VIEW_PROFILING_COMMAND
{
    .Id = "view.profiling",
    .Text = "&Profiling",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Choose CPU, GPU or Both and manage Perfetto recordings.",
    .IsCheckable = false,
};

inline constexpr EditorCommand VIEW_NATIVE_DEBUGGER_COMMAND
{
    .Id = "view.nativeDebugger",
    .Text = "Native &Debugger",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Inspect breakpoints, frames and copied variables for Live Play's GameHost.",
    .IsCheckable = false,
};

inline constexpr EditorCommand VIEW_LOGIC_COMMAND
{
    .Id = "view.logic",
    .Text = "&Logic",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Write, build and debug C++ render callbacks and the variables they share.",
    .IsCheckable = false,
};

// Code-editor commands whose bindings the keymap profiles own (CE16/CE26). Each
// is bound with a WidgetWithChildren shortcut context on the code editor so F9
// and the fold chords only fire while a code view has focus. The breakpoint
// gutter action and the fold ranges land in later milestones (M8, M3); the
// commands and their reserved bindings are registered now so the keymap profiles
// and the shortcut-collision tests cover them.
inline constexpr EditorCommand EDITOR_TOGGLE_BREAKPOINT_COMMAND
{
    .Id = "editor.toggleBreakpoint",
    .Text = "Toggle &Breakpoint",
    .ToolbarText = "",
    .Shortcut = "F9",
    .Help = "Toggle a breakpoint on the current line of the active code editor.",
    .IsCheckable = false,
};
// Tab indents in a code editor, so a keyboard user needs a way out (WCAG 2.1.2, no keyboard trap). As in
// VS Code, Ctrl+M switches Tab to moving focus; macOS keeps Command+M for Minimize, so there it is
// Control+Shift+M (Qt's Meta is the physical Control key on macOS).
#if defined(Q_OS_MACOS)
inline constexpr const char* TAB_MOVES_FOCUS_SHORTCUT = "Meta+Shift+M";
#else
inline constexpr const char* TAB_MOVES_FOCUS_SHORTCUT = "Ctrl+M";
#endif
/// Code editor formatting commands; the keymap owns their shortcuts in both profiles.
inline constexpr const char* FORMAT_DOCUMENT_COMMAND_ID = "codeEditorFormat";
inline constexpr const char* SHADER_STYLE_COMMAND_ID = "codeEditorShaderStyle";
inline constexpr const char* FORMAT_SELECTION_COMMAND_ID = "codeEditorFormatSelection";

inline constexpr EditorCommand EDITOR_TAB_MOVES_FOCUS_COMMAND
{
    .Id = "editor.tabMovesFocus",
    .Text = "Tab &Moves Focus",
    .ToolbarText = "",
    .Shortcut = TAB_MOVES_FOCUS_SHORTCUT,
    .Help = "Make Tab and Shift+Tab move focus out of code editors instead of indenting. Run again to indent.",
    .IsCheckable = true,
};
// Folding actions share one catalogue across editor views, keymaps and the palette.
enum class CodeFoldCommand : foundation::uint8
{
    Toggle,
    Fold,
    Unfold,
    FoldRecursively,
    UnfoldRecursively,
    FoldAll,
    UnfoldAll,
    ToggleAll,
    FoldLevel,
    FoldComments,
    FoldRegions,
    FoldSelection,
    RemoveManual,
    GoToParent,
    GoToNext,
    GoToPrevious,
};

struct CodeFoldCommandDescriptor final
{
    EditorCommand Command;
    CodeFoldCommand Operation;
    const char* LudusShortcut;
    const char* VsCodeShortcut;
    foundation::int32 Level;
};

#if defined(Q_OS_MACOS)
inline constexpr const char* CODE_FOLD_SHORTCUT = "Ctrl+Alt+[";
inline constexpr const char* CODE_UNFOLD_SHORTCUT = "Ctrl+Alt+]";
inline constexpr const char* LUDUS_TOGGLE_FOLD_SHORTCUT = "Meta+M, Meta+M";
inline constexpr const char* LUDUS_TOGGLE_ALL_FOLDS_SHORTCUT = "Meta+M, Meta+L";
inline constexpr const char* LUDUS_FOLD_LEVEL_ONE_SHORTCUT = "Meta+M, Meta+O";
inline constexpr const char* LUDUS_FOLD_SELECTION_SHORTCUT = "Meta+M, Meta+H";
#else
inline constexpr const char* CODE_FOLD_SHORTCUT = "Ctrl+Shift+[";
inline constexpr const char* CODE_UNFOLD_SHORTCUT = "Ctrl+Shift+]";
inline constexpr const char* LUDUS_TOGGLE_FOLD_SHORTCUT = "Ctrl+Alt+M, Ctrl+Alt+M";
inline constexpr const char* LUDUS_TOGGLE_ALL_FOLDS_SHORTCUT = "Ctrl+Alt+M, Ctrl+Alt+L";
inline constexpr const char* LUDUS_FOLD_LEVEL_ONE_SHORTCUT = "Ctrl+Alt+M, Ctrl+Alt+O";
inline constexpr const char* LUDUS_FOLD_SELECTION_SHORTCUT = "Ctrl+Alt+M, Ctrl+Alt+H";
#endif
inline constexpr foundation::int32 CODE_FOLD_LEVEL_3 = 3;
inline constexpr foundation::int32 CODE_FOLD_LEVEL_4 = 4;
inline constexpr foundation::int32 CODE_FOLD_LEVEL_5 = 5;
inline constexpr foundation::int32 CODE_FOLD_LEVEL_6 = 6;
inline constexpr foundation::int32 CODE_FOLD_LEVEL_7 = 7;
inline constexpr foundation::usize CODE_FOLD_COMMAND_COUNT = 22;
inline constexpr foundation::StaticArray<CodeFoldCommandDescriptor, CODE_FOLD_COMMAND_COUNT> CODE_FOLD_COMMANDS = {{
    {{"editor.toggleFold", "Toggle Fold", "", "", "", false},
     CodeFoldCommand::Toggle,
     LUDUS_TOGGLE_FOLD_SHORTCUT,
     "Ctrl+K, Ctrl+L",
     0},
    {{"editor.fold", "Fold", "", "", "", false}, CodeFoldCommand::Fold, CODE_FOLD_SHORTCUT, CODE_FOLD_SHORTCUT, 0},
    {{"editor.unfold", "Unfold", "", "", "", false},
     CodeFoldCommand::Unfold,
     CODE_UNFOLD_SHORTCUT,
     CODE_UNFOLD_SHORTCUT,
     0},
    {{"editor.foldRecursively", "Fold Recursively", "", "", "", false},
     CodeFoldCommand::FoldRecursively,
     "",
     "Ctrl+K, Ctrl+[",
     0},
    {{"editor.unfoldRecursively", "Unfold Recursively", "", "", "", false},
     CodeFoldCommand::UnfoldRecursively,
     "",
     "Ctrl+K, Ctrl+]",
     0},
    {{"editor.foldAll", "Fold All", "", "", "", false}, CodeFoldCommand::FoldAll, "Ctrl+Shift+-", "Ctrl+K, Ctrl+0", 0},
    {{"editor.unfoldAll", "Unfold All", "", "", "", false},
     CodeFoldCommand::UnfoldAll,
     "Ctrl+Shift+=",
     "Ctrl+K, Ctrl+J",
     0},
    {{"editor.toggleAllFolds", "Toggle All Folds", "", "", "", false},
     CodeFoldCommand::ToggleAll,
     LUDUS_TOGGLE_ALL_FOLDS_SHORTCUT,
     "",
     0},
    {{"editor.foldLevel1", "Fold Level 1", "", "", "", false},
     CodeFoldCommand::FoldLevel,
     LUDUS_FOLD_LEVEL_ONE_SHORTCUT,
     "Ctrl+K, Ctrl+1",
     1},
    {{"editor.foldLevel2", "Fold Level 2", "", "", "", false}, CodeFoldCommand::FoldLevel, "", "Ctrl+K, Ctrl+2", 2},
    {{"editor.foldLevel3", "Fold Level 3", "", "", "", false},
     CodeFoldCommand::FoldLevel,
     "",
     "Ctrl+K, Ctrl+3",
     CODE_FOLD_LEVEL_3},
    {{"editor.foldLevel4", "Fold Level 4", "", "", "", false},
     CodeFoldCommand::FoldLevel,
     "",
     "Ctrl+K, Ctrl+4",
     CODE_FOLD_LEVEL_4},
    {{"editor.foldLevel5", "Fold Level 5", "", "", "", false},
     CodeFoldCommand::FoldLevel,
     "",
     "Ctrl+K, Ctrl+5",
     CODE_FOLD_LEVEL_5},
    {{"editor.foldLevel6", "Fold Level 6", "", "", "", false},
     CodeFoldCommand::FoldLevel,
     "",
     "Ctrl+K, Ctrl+6",
     CODE_FOLD_LEVEL_6},
    {{"editor.foldLevel7", "Fold Level 7", "", "", "", false},
     CodeFoldCommand::FoldLevel,
     "",
     "Ctrl+K, Ctrl+7",
     CODE_FOLD_LEVEL_7},
    {{"editor.foldAllComments", "Fold All Comments", "", "", "", false},
     CodeFoldCommand::FoldComments,
     "",
     "Ctrl+K, Ctrl+/",
     0},
    {{"editor.foldAllRegions", "Fold All Regions", "", "", "", false},
     CodeFoldCommand::FoldRegions,
     "",
     "Ctrl+K, Ctrl+8",
     0},
    {{"editor.foldSelection", "Fold Selection", "", "", "", false},
     CodeFoldCommand::FoldSelection,
     LUDUS_FOLD_SELECTION_SHORTCUT,
     "Ctrl+K, Ctrl+,",
     0},
    {{"editor.removeManualFold", "Remove Manual Fold", "", "", "", false},
     CodeFoldCommand::RemoveManual,
     "",
     "Ctrl+K, Ctrl+.",
     0},
    {{"editor.goToParentFold", "Go to Parent Fold", "", "", "", false}, CodeFoldCommand::GoToParent, "", "", 0},
    {{"editor.goToNextFold", "Go to Next Fold", "", "", "", false}, CodeFoldCommand::GoToNext, "", "", 0},
    {{"editor.goToPreviousFold", "Go to Previous Fold", "", "", "", false}, CodeFoldCommand::GoToPrevious, "", "", 0},
}};

// Tool-window commands show and focus one tool window, like Visual Studio's View menu.
inline constexpr EditorCommand VIEW_PROJECT_EXPLORER_COMMAND
{
    .Id = "view.projectExplorer",
    .Text = "&Project Explorer",
    .ToolbarText = "",
    .Shortcut = "Ctrl+Alt+L",
    .Help = "Show the project's worlds, render graphs, shaders and content.",
    .IsCheckable = false,
};
inline constexpr EditorCommand VIEW_PROPERTIES_COMMAND
{
    .Id = "view.properties",
    .Text = "P&roperties",
    .ToolbarText = "",
    .Shortcut = "F4",
    .Help = "Show the properties of the active document's selection.",
    .IsCheckable = false,
};
inline constexpr EditorCommand VIEW_ERROR_LIST_COMMAND
{
    .Id = "view.errorList",
    .Text = "&Error List",
    .ToolbarText = "",
    .Shortcut = "Ctrl+Alt+E",
    .Help = "Show render-graph, shader and build diagnostics.",
    .IsCheckable = false,
};
inline constexpr EditorCommand VIEW_OUTPUT_COMMAND
{
    .Id = "view.output",
    .Text = "&Output",
    .ToolbarText = "",
    .Shortcut = "Ctrl+Alt+O",
    .Help = "Show build, tool and runtime output.",
    .IsCheckable = false,
};

inline constexpr EditorCommand VIEW_CONTENT_COMMAND
{
    .Id = "view.content",
    .Text = "&Content",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Show the project's content catalog and imports.",
    .IsCheckable = false,
};
inline constexpr EditorCommand VIEW_LIVE_INSPECTOR_COMMAND
{
    .Id = "view.liveInspector",
    .Text = "&Live Inspector",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Show the running game's live properties.",
    .IsCheckable = false,
};
inline constexpr EditorCommand VIEW_RENDER_PREVIEW_COMMAND
{
    .Id = "view.renderPreview",
    .Text = "Render Pre&view",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Show the render-graph preview of the World viewport.",
    .IsCheckable = false,
};
// Undo history of the active document; the same action sits in the Edit and View menus.
inline constexpr EditorCommand EDIT_HISTORY_COMMAND
{
    .Id = "edit.history",
    .Text = "&History",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Show the active document's undo history; choose an edit to return to that state.",
    .IsCheckable = false,
};
inline constexpr EditorCommand VIEW_TIMING_COMMAND
{
    .Id = "view.timing",
    .Text = "&Timing",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Show the running game's frame timing.",
    .IsCheckable = false,
};
// Collapse or reopen the bottom tool-window group (Project Explorer, Content and the diagnostics), as VS Code's panel.
inline constexpr EditorCommand VIEW_BOTTOM_PANEL_COMMAND
{
    .Id = "view.bottomPanel",
    .Text = "&Bottom Panel",
    .ToolbarText = "",
    .Shortcut = "Ctrl+J",
    .Help = "Collapse the tool windows under the documents to give the viewport their height, or open them again.",
    .IsCheckable = true,
};
// Focus the active graph canvas or the World viewport with the established full-screen gesture.
inline constexpr EditorCommand VIEW_FOCUS_VIEWPORT_COMMAND
{
    .Id = "view.focusViewport",
    .Text = "&Focus Viewport",
    .ToolbarText = "",
    .Shortcut = "Shift+Alt+Return",
    .Help = "Hide tool windows, toolbars and document controls to focus the active Source editor, render graph or "
            "World viewport. Run "
            "again to "
            "restore the previous arrangement exactly.",
    .IsCheckable = true,
};

inline constexpr EditorCommand VIEW_RENDERING_WORKSPACE_COMMAND
{
    .Id = "view.renderingWorkspace",
    .Text = "&Rendering Workspace",
    .ToolbarText = "Rendering",
    .Shortcut = "",
    .Help = "Arrange the current graph, its package shader and the interactive World with this project's rendering "
            "layout, or a suggested one on first use.",
    .IsCheckable = false,
};

// Rendering layouts (View > Rendering Layout). Applying a layout only rearranges views: it never saves, builds or
// changes the current graph, World, camera or pins.
inline constexpr EditorCommand VIEW_SAVE_RENDERING_LAYOUT_COMMAND
{
    .Id = "view.saveRenderingLayout",
    .Text = "&Save Layout As...",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Save the current arrangement of documents and tool windows under a name.",
    .IsCheckable = false,
};

inline constexpr EditorCommand VIEW_RESTORE_RENDERING_PRESET_COMMAND
{
    .Id = "view.restoreRenderingPreset",
    .Text = "&Restore Preset Layout",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Return the current rendering layout to its original arrangement. Drafts, history and the camera stay as "
            "they are.",
    .IsCheckable = false,
};

inline constexpr EditorCommand VIEW_PREVIOUS_RENDERING_LAYOUT_COMMAND
{
    .Id = "view.previousRenderingLayout",
    .Text = "&Previous Layout",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Return to the arrangement shown before the last layout change.",
    .IsCheckable = false,
};

inline constexpr EditorCommand VIEW_FOCUS_PANE_COMMAND
{
    .Id = "view.focusPane",
    .Text = "&Focus Pane",
    .ToolbarText = "",
    .Shortcut = "Ctrl+Alt+Return",
    .Help = "Enlarge the active document pane, or return to the split with its sizes, scroll positions and focus.",
    .IsCheckable = true,
};

inline constexpr EditorCommand VIEW_CODE_VIEWPORT_COMMAND
{
    .Id = "view.codeAndViewport",
    .Text = "Code and &Viewport",
    .ToolbarText = "Code + Viewport",
    .Shortcut = "Ctrl+Alt+V",
    .Help = "Show Source beside the existing interactive World viewport. This project's split is remembered.",
    .IsCheckable = false,
};

// Document commands open one document view in the central document well.
inline constexpr EditorCommand PROJECT_SETTINGS_COMMAND
{
    .Id = "project.settings",
    .Text = "Project &Settings",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Open the project's name, build profile and launch settings.",
    .IsCheckable = false,
};
inline constexpr EditorCommand WINDOW_CLOSE_ALL_DOCUMENTS_COMMAND
{
    .Id = "window.closeAllDocuments",
    .Text = "Close &All Documents",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Close every document tab. Drafts stay open; reopen them from Project Explorer or the Window menu.",
    .IsCheckable = false,
};

// Tools commands open editor-wide preferences.
inline constexpr EditorCommand TOOLS_OPTIONS_COMMAND
{
    .Id = "tools.options",
    .Text = "&Options...",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Edit editor preferences, including render-graph shader tools and the native shader worker.",
    .IsCheckable = false,
};

// The command palette searches every menu command; Run Command in Context lists only those available now.
inline constexpr EditorCommand TOOLS_COMMAND_PALETTE_COMMAND
{
    .Id = "tools.commandPalette",
    .Text = "&Command Palette...",
    .ToolbarText = "Find Command",
    .Shortcut = "Ctrl+K",
    .Help = "Search every command by name and run it.",
    .IsCheckable = false,
};
inline constexpr EditorCommand TOOLS_RUN_IN_CONTEXT_COMMAND
{
    .Id = "tools.runInContext",
    .Text = "Run Command in &Context...",
    .ToolbarText = "",
    .Shortcut = "F3",
    .Help = "Search only the commands that can run right now, and run one.",
    .IsCheckable = false,
};

// Window commands arrange documents and tool windows.
// Qt maps Meta to the physical Control key on macOS; Ctrl maps to Command.
#if defined(Q_OS_MACOS)
inline constexpr const char* DOCUMENT_SWITCH_SHORTCUT = "Meta+Tab";
inline constexpr const char* DOCUMENT_SWITCH_REVERSE_SHORTCUT = "Meta+Shift+Tab";
#else
inline constexpr const char* DOCUMENT_SWITCH_SHORTCUT = "Alt+Tab";
inline constexpr const char* DOCUMENT_SWITCH_REVERSE_SHORTCUT = "Alt+Shift+Tab";
#endif
inline constexpr EditorCommand WINDOW_NEXT_DOCUMENT_COMMAND
{
    .Id = "window.nextDocument",
    .Text = "Next &Document",
    .ToolbarText = "",
    .Shortcut = DOCUMENT_SWITCH_SHORTCUT,
    .Help = "Activate the next open document in tab order, wrapping across tab groups.",
    .IsCheckable = false,
};
inline constexpr EditorCommand WINDOW_PREVIOUS_DOCUMENT_COMMAND
{
    .Id = "window.previousDocument",
    .Text = "Previous D&ocument",
    .ToolbarText = "",
    .Shortcut = DOCUMENT_SWITCH_REVERSE_SHORTCUT,
    .Help = "Activate the previous open document in tab order, wrapping across tab groups.",
    .IsCheckable = false,
};
inline constexpr EditorCommand WINDOW_NEW_VERTICAL_GROUP_COMMAND
{
    .Id = "window.newVerticalTabGroup",
    .Text = "New &Vertical Tab Group",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Move the active document into a new tab group beside the current one.",
    .IsCheckable = false,
};
inline constexpr EditorCommand WINDOW_NEW_HORIZONTAL_GROUP_COMMAND
{
    .Id = "window.newHorizontalTabGroup",
    .Text = "New &Horizontal Tab Group",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Move the active document into a new tab group below the current one.",
    .IsCheckable = false,
};
inline constexpr EditorCommand WINDOW_MOVE_NEXT_GROUP_COMMAND
{
    .Id = "window.moveToNextTabGroup",
    .Text = "Move to &Next Tab Group",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Move the active document into the next tab group.",
    .IsCheckable = false,
};
inline constexpr EditorCommand WINDOW_MOVE_PREVIOUS_GROUP_COMMAND
{
    .Id = "window.moveToPreviousTabGroup",
    .Text = "Move to P&revious Tab Group",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Move the active document into the previous tab group.",
    .IsCheckable = false,
};
inline constexpr EditorCommand WINDOW_MERGE_GROUPS_COMMAND
{
    .Id = "window.mergeTabGroups",
    .Text = "&Merge All Tab Groups",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Move every open document back into one tab group.",
    .IsCheckable = false,
};
inline constexpr EditorCommand WINDOW_FLOAT_DOCUMENT_COMMAND
{
    .Id = "window.floatDocument",
    .Text = "&Float Document",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Move the active document into its own window. Closing that window docks the document again.",
    .IsCheckable = false,
};
inline constexpr EditorCommand WINDOW_DOCK_DOCUMENT_COMMAND
{
    .Id = "window.dockDocument",
    .Text = "&Dock Document",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Return the active floating document to the main window.",
    .IsCheckable = false,
};
inline constexpr EditorCommand WINDOW_CLOSE_DOCUMENT_COMMAND
{
    .Id = "window.closeDocument",
    .Text = "&Close Document",
    .ToolbarText = "",
    .Shortcut = "Ctrl+W",
    .Help = "Close the active document tab and keep its draft available to reopen.",
    .IsCheckable = false,
};
inline constexpr EditorCommand WINDOW_REOPEN_DOCUMENT_COMMAND
{
    .Id = "window.reopenClosedDocument",
    .Text = "&Reopen Closed Document",
    .ToolbarText = "",
    .Shortcut = "Ctrl+Shift+T",
    .Help = "Reopen and focus the most recently closed workspace tab.",
    .IsCheckable = false,
};
inline constexpr EditorCommand WINDOW_RESET_LAYOUT_COMMAND
{
    .Id = "resetWorkspaceLayout",
    .Text = "Reset Window &Layout",
    .ToolbarText = "",
    .Shortcut = "",
    .Help = "Restore the default document and tool-window layout. Documents and drafts are unchanged.",
    .IsCheckable = false,
};

/// Create the single QAction for a catalogue command, owned by owner. The caller connects
/// triggered/toggled and adds the same action to every menu and toolbar that shows it.
[[nodiscard]] QAction* CreateEditorCommand(const EditorCommand& command, QObject* owner);
} // namespace ludus::editor
