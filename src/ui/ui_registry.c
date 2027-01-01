/*
 * Lunivect UI - widget class, property, and event registries (T2-UI-01, RFC-0011 §4.2, §6, §7.1).
 * SPDX-License-Identifier: MIT
 */
#include "ui_class_list.h"
#include "ui_internal.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct LnvUiBuiltinIdMap_ {
    const char *name;
    uint32_t id;
} LnvUiBuiltinIdMap_;

/* Canonical built-in IDs generated in ui_widgets.h (RFC-0011 §6, §13.3). */
static const LnvUiBuiltinIdMap_ lnv_uireg_builtin_widgets_[] = {
    {"Node", LNV_WIDGET_NODE},
    {"Control", LNV_WIDGET_CONTROL},
    {"Absolute", LNV_WIDGET_ABSOLUTE},
    {"Button", LNV_WIDGET_BUTTON},
    {"Canvas", LNV_WIDGET_CANVAS},
    {"CheckBox", LNV_WIDGET_CHECK_BOX},
    {"Column", LNV_WIDGET_COLUMN},
    {"Dock", LNV_WIDGET_DOCK},
    {"Grid", LNV_WIDGET_GRID},
    {"Icon", LNV_WIDGET_ICON},
    {"Image", LNV_WIDGET_IMAGE},
    {"Panel", LNV_WIDGET_PANEL},
    {"ProgressBar", LNV_WIDGET_PROGRESS_BAR},
    {"RadioButton", LNV_WIDGET_RADIO_BUTTON},
    {"Root", LNV_WIDGET_ROOT},
    {"Row", LNV_WIDGET_ROW},
    {"ScrollArea", LNV_WIDGET_SCROLL_AREA},
    {"ScrollView", LNV_WIDGET_SCROLL_VIEW},
    {"Slider", LNV_WIDGET_SLIDER},
    {"Stack", LNV_WIDGET_STACK},
    {"Switch", LNV_WIDGET_SWITCH},
    {"Text", LNV_WIDGET_TEXT},
    {"TextField", LNV_WIDGET_TEXT_FIELD},
    {"Tooltip", LNV_WIDGET_TOOLTIP},
    {"Window", LNV_WIDGET_WINDOW},
    {"ListView", LNV_WIDGET_LIST_VIEW},
    {"SplitView", LNV_WIDGET_SPLIT_VIEW},
    {"Dialog", LNV_WIDGET_DIALOG},
    {"Menu", LNV_WIDGET_MENU},
    {"MenuItem", LNV_WIDGET_MENU_ITEM},
    {"MenuSeparator", LNV_WIDGET_MENU_SEPARATOR},
    {"TabView", LNV_WIDGET_TAB_VIEW},
    {"VideoView", LNV_WIDGET_VIDEO_VIEW},
    {"TextArea", LNV_WIDGET_TEXT_AREA},
    {"ComboBox", LNV_WIDGET_COMBO_BOX},
    {"Toast", LNV_WIDGET_TOAST},
    {"SpinBox", LNV_WIDGET_SPIN_BOX},
    {"RichText", LNV_WIDGET_RICH_TEXT},
    {"TreeView", LNV_WIDGET_TREE_VIEW},
    {"TableView", LNV_WIDGET_TABLE_VIEW},
    {"PropertyGrid", LNV_WIDGET_PROPERTY_GRID},
    {"DockSpace", LNV_WIDGET_DOCK_SPACE},
    {"StatusBar", LNV_WIDGET_STATUS_BAR},
    {"ToolBar", LNV_WIDGET_TOOL_BAR},
    {"CommandPalette", LNV_WIDGET_COMMAND_PALETTE},
    {"MenuBar", LNV_WIDGET_MENU_BAR},
    {"Calendar", LNV_WIDGET_CALENDAR},
    {"DateTimePicker", LNV_WIDGET_DATE_TIME_PICKER},
    {"ColorPicker", LNV_WIDGET_COLOR_PICKER},
    {"ColorWell", LNV_WIDGET_COLOR_WELL},
    {"FontPicker", LNV_WIDGET_FONT_PICKER},
    {"EffectText", LNV_WIDGET_EFFECT_TEXT},
    {"AnimatedImage", LNV_WIDGET_ANIMATED_IMAGE},
    {"ParticleView", LNV_WIDGET_PARTICLE_VIEW},
    {"TiltView", LNV_WIDGET_TILT_VIEW},
    {"MirrorView", LNV_WIDGET_MIRROR_VIEW},
    {"GlassView", LNV_WIDGET_GLASS_VIEW},
    {"Viewport3D", LNV_WIDGET_VIEWPORT3D},
};

static const LnvUiBuiltinIdMap_ lnv_uireg_builtin_props_[] = {
    {"Absolute.bottom", LNV_PROP_ABSOLUTE_BOTTOM},
    {"Absolute.left", LNV_PROP_ABSOLUTE_LEFT},
    {"Absolute.right", LNV_PROP_ABSOLUTE_RIGHT},
    {"Absolute.top", LNV_PROP_ABSOLUTE_TOP},
    {"Dock.side", LNV_PROP_DOCK_SIDE},
    {"Grid.column", LNV_PROP_GRID_COLUMN},
    {"Grid.columnSpan", LNV_PROP_GRID_COLUMN_SPAN},
    {"Grid.row", LNV_PROP_GRID_ROW},
    {"Grid.rowSpan", LNV_PROP_GRID_ROW_SPAN},
    {"accessibleDescription", LNV_PROP_ACCESSIBLE_DESCRIPTION},
    {"accessibleHeading", LNV_PROP_ACCESSIBLE_HEADING},
    {"accessibleHidden", LNV_PROP_ACCESSIBLE_HIDDEN},
    {"accessibleName", LNV_PROP_ACCESSIBLE_NAME},
    {"background", LNV_PROP_BACKGROUND},
    {"borderBrush", LNV_PROP_BORDER_BRUSH},
    {"borderThickness", LNV_PROP_BORDER_THICKNESS},
    {"checked", LNV_PROP_CHECKED},
    {"clip", LNV_PROP_CLIP},
    {"columnGap", LNV_PROP_COLUMN_GAP},
    {"columns", LNV_PROP_COLUMNS},
    {"command", LNV_PROP_COMMAND},
    {"cornerRadius", LNV_PROP_CORNER_RADIUS},
    {"crossAlign", LNV_PROP_CROSS_ALIGN},
    {"cursor", LNV_PROP_CURSOR},
    {"direction", LNV_PROP_DIRECTION},
    {"enabled", LNV_PROP_ENABLED},
    {"fit", LNV_PROP_FIT},
    {"focusScope", LNV_PROP_FOCUS_SCOPE},
    {"focusable", LNV_PROP_FOCUSABLE},
    {"fontFamily", LNV_PROP_FONT_FAMILY},
    {"fontSize", LNV_PROP_FONT_SIZE},
    {"fontStyle", LNV_PROP_FONT_STYLE},
    {"fontWeight", LNV_PROP_FONT_WEIGHT},
    {"foreground", LNV_PROP_FOREGROUND},
    {"gap", LNV_PROP_GAP},
    {"groupName", LNV_PROP_GROUP_NAME},
    {"hAlign", LNV_PROP_H_ALIGN},
    {"height", LNV_PROP_HEIGHT},
    {"hitTestVisible", LNV_PROP_HIT_TEST_VISIBLE},
    {"iconName", LNV_PROP_ICON_NAME},
    {"iconSize", LNV_PROP_ICON_SIZE},
    {"indeterminate", LNV_PROP_INDETERMINATE},
    {"lang", LNV_PROP_LANG},
    {"lastChildFill", LNV_PROP_LAST_CHILD_FILL},
    {"lineHeight", LNV_PROP_LINE_HEIGHT},
    {"mainAlign", LNV_PROP_MAIN_ALIGN},
    {"margin", LNV_PROP_MARGIN},
    {"max", LNV_PROP_MAX},
    {"maxHeight", LNV_PROP_MAX_HEIGHT},
    {"maxLength", LNV_PROP_MAX_LENGTH},
    {"maxLines", LNV_PROP_MAX_LINES},
    {"maxWidth", LNV_PROP_MAX_WIDTH},
    {"min", LNV_PROP_MIN},
    {"minHeight", LNV_PROP_MIN_HEIGHT},
    {"minWidth", LNV_PROP_MIN_WIDTH},
    {"mirror", LNV_PROP_MIRROR},
    {"opacity", LNV_PROP_OPACITY},
    {"orientation", LNV_PROP_ORIENTATION},
    {"padding", LNV_PROP_PADDING},
    {"password", LNV_PROP_PASSWORD},
    {"placeholder", LNV_PROP_PLACEHOLDER},
    {"readOnly", LNV_PROP_READ_ONLY},
    {"rowGap", LNV_PROP_ROW_GAP},
    {"rows", LNV_PROP_ROWS},
    {"scrollOffset", LNV_PROP_SCROLL_OFFSET},
    {"scrollX", LNV_PROP_SCROLL_X},
    {"scrollY", LNV_PROP_SCROLL_Y},
    {"selectable", LNV_PROP_SELECTABLE},
    {"source", LNV_PROP_SOURCE},
    {"step", LNV_PROP_STEP},
    {"tabIndex", LNV_PROP_TAB_INDEX},
    {"text", LNV_PROP_TEXT},
    {"textAlign", LNV_PROP_TEXT_ALIGN},
    {"textDecoration", LNV_PROP_TEXT_DECORATION},
    {"textDecorationColor", LNV_PROP_TEXT_DECORATION_COLOR},
    {"textDecorationStyle", LNV_PROP_TEXT_DECORATION_STYLE},
    {"textOverflow", LNV_PROP_TEXT_OVERFLOW},
    {"textWrap", LNV_PROP_TEXT_WRAP},
    {"tint", LNV_PROP_TINT},
    {"title", LNV_PROP_TITLE},
    {"toolTip", LNV_PROP_TOOL_TIP},
    {"transform", LNV_PROP_TRANSFORM},
    {"transformOrigin", LNV_PROP_TRANSFORM_ORIGIN},
    {"vAlign", LNV_PROP_V_ALIGN},
    {"value", LNV_PROP_VALUE},
    {"variant", LNV_PROP_VARIANT},
    {"visibility", LNV_PROP_VISIBILITY},
    {"width", LNV_PROP_WIDTH},
    {"windowChrome", LNV_PROP_WINDOW_CHROME},
    {"wrap", LNV_PROP_WRAP},
    {"zIndex", LNV_PROP_Z_INDEX},
    {"SplitView.collapsed", LNV_PROP_SPLIT_VIEW_COLLAPSED},
    {"SplitView.collapsible", LNV_PROP_SPLIT_VIEW_COLLAPSIBLE},
    {"SplitView.maxSize", LNV_PROP_SPLIT_VIEW_MAX_SIZE},
    {"SplitView.minSize", LNV_PROP_SPLIT_VIEW_MIN_SIZE},
    {"SplitView.size", LNV_PROP_SPLIT_VIEW_SIZE},
    {"estimatedItemExtent", LNV_PROP_ESTIMATED_ITEM_EXTENT},
    {"itemExtent", LNV_PROP_ITEM_EXTENT},
    {"liveResize", LNV_PROP_LIVE_RESIZE},
    {"overscan", LNV_PROP_OVERSCAN},
    {"scrollBarVisibility", LNV_PROP_SCROLL_BAR_VISIBILITY},
    {"selectionMode", LNV_PROP_SELECTION_MODE},
    {"splitterHitThickness", LNV_PROP_SPLITTER_HIT_THICKNESS},
    {"splitterThickness", LNV_PROP_SPLITTER_THICKNESS},
    {"TabView.closable", LNV_PROP_TAB_VIEW_CLOSABLE},
    {"TabView.disabled", LNV_PROP_TAB_VIEW_DISABLED},
    {"TabView.iconName", LNV_PROP_TAB_VIEW_ICON_NAME},
    {"TabView.title", LNV_PROP_TAB_VIEW_TITLE},
    {"checkable", LNV_PROP_CHECKABLE},
    {"dismissible", LNV_PROP_DISMISSIBLE},
    {"modal", LNV_PROP_MODAL},
    {"selectedIndex", LNV_PROP_SELECTED_INDEX},
    {"shortcutText", LNV_PROP_SHORTCUT_TEXT},
    {"showCloseButton", LNV_PROP_SHOW_CLOSE_BUTTON},
    {"submenu", LNV_PROP_SUBMENU},
    {"tabBarAlignment", LNV_PROP_TAB_BAR_ALIGNMENT},
    {"tabOverflow", LNV_PROP_TAB_OVERFLOW},
    {"tabPlacement", LNV_PROP_TAB_PLACEMENT},
    {"accessibleLiveRegion", LNV_PROP_ACCESSIBLE_LIVE_REGION},
    {"sampling", LNV_PROP_SAMPLING},
    {"acceptTab", LNV_PROP_ACCEPT_TAB},
    {"maxVisibleLines", LNV_PROP_MAX_VISIBLE_LINES},
    {"minLines", LNV_PROP_MIN_LINES},
    {"tabSize", LNV_PROP_TAB_SIZE},
    {"wordWrap", LNV_PROP_WORD_WRAP},
    {"showSubtitles", LNV_PROP_SHOW_SUBTITLES},
    {"subtitleFontSize", LNV_PROP_SUBTITLE_FONT_SIZE},
    {"subtitleColor", LNV_PROP_SUBTITLE_COLOR},
    {"subtitleBackground", LNV_PROP_SUBTITLE_BACKGROUND},
    {"subtitleMarginBottom", LNV_PROP_SUBTITLE_MARGIN_BOTTOM},
    {"editable", LNV_PROP_EDITABLE},
    {"filterable", LNV_PROP_FILTERABLE},
    {"maxDropdownHeight", LNV_PROP_MAX_DROPDOWN_HEIGHT},
    {"maxVisible", LNV_PROP_MAX_VISIBLE},
    {"open", LNV_PROP_OPEN},
    {"placement", LNV_PROP_PLACEMENT},
    {"decimals", LNV_PROP_DECIMALS},
    {"filterText", LNV_PROP_FILTER_TEXT},
    {"headerHeight", LNV_PROP_HEADER_HEIGHT},
    {"indent", LNV_PROP_INDENT},
    {"rowHeight", LNV_PROP_ROW_HEIGHT},
    {"showHeader", LNV_PROP_SHOW_HEADER},
    {"nameColumnRatio", LNV_PROP_NAME_COLUMN_RATIO},
    {"showDescriptions", LNV_PROP_SHOW_DESCRIPTIONS},
    {"allowClose", LNV_PROP_ALLOW_CLOSE},
    {"smoothScroll", LNV_PROP_SMOOTH_SCROLL},
    {"scrollBarStyle", LNV_PROP_SCROLL_BAR_STYLE},
    {"contentInsets", LNV_PROP_CONTENT_INSETS},
    {"minTileExtent", LNV_PROP_MIN_TILE_EXTENT},
    {"crossGap", LNV_PROP_CROSS_GAP},
    {"tileAspect", LNV_PROP_TILE_ASPECT},
    {"letterSpacing", LNV_PROP_LETTER_SPACING},
    {"fontFeatures", LNV_PROP_FONT_FEATURES},
    {"fitMode", LNV_PROP_FIT_MODE},
    {"minFontSize", LNV_PROP_MIN_FONT_SIZE},
    {"allowFloating", LNV_PROP_ALLOW_FLOATING},
    {"tabBarHeight", LNV_PROP_TAB_BAR_HEIGHT},
    {"displayMode", LNV_PROP_DISPLAY_MODE},
    {"overflowEnabled", LNV_PROP_OVERFLOW_ENABLED},
    {"autoHideOnNativeAppMenu", LNV_PROP_AUTO_HIDE_ON_NATIVE_APP_MENU},
    {"showMnemonics", LNV_PROP_SHOW_MNEMONICS},
    {"filter", LNV_PROP_FILTER},
    {"boxShadow", LNV_PROP_BOX_SHADOW},
    {"backdropFilter", LNV_PROP_BACKDROP_FILTER},
    {"dropTypes", LNV_PROP_DROP_TYPES},
    {"dropActions", LNV_PROP_DROP_ACTIONS},
    {"canReorder", LNV_PROP_CAN_REORDER},
    {"dropPlaces", LNV_PROP_DROP_PLACES},
    {"textDrag", LNV_PROP_TEXT_DRAG},
    {"edgeFade", LNV_PROP_EDGE_FADE},
    {"date", LNV_PROP_DATE},
    {"firstDayOfWeek", LNV_PROP_FIRST_DAY_OF_WEEK},
    {"maxDate", LNV_PROP_MAX_DATE},
    {"minDate", LNV_PROP_MIN_DATE},
    {"showWeekNumbers", LNV_PROP_SHOW_WEEK_NUMBERS},
    {"today", LNV_PROP_TODAY},
    {"allowEmpty", LNV_PROP_ALLOW_EMPTY},
    {"dateTime", LNV_PROP_DATE_TIME},
    {"maxDateTime", LNV_PROP_MAX_DATE_TIME},
    {"minDateTime", LNV_PROP_MIN_DATE_TIME},
    {"parts", LNV_PROP_PARTS},
    {"showSeconds", LNV_PROP_SHOW_SECONDS},
    {"color", LNV_PROP_COLOR},
    {"showAlpha", LNV_PROP_SHOW_ALPHA},
    {"family", LNV_PROP_FAMILY},
    {"TabView.dirty", LNV_PROP_TAB_VIEW_DIRTY},
    {"TabView.pinned", LNV_PROP_TAB_VIEW_PINNED},
    {"tabSwitchMode", LNV_PROP_TAB_SWITCH_MODE},
    {"enterMotion", LNV_PROP_ENTER_MOTION},
    {"exitMotion", LNV_PROP_EXIT_MOTION},
    {"moveMotion", LNV_PROP_MOVE_MOTION},
    {"motionId", LNV_PROP_MOTION_ID},
    {"motionDuration", LNV_PROP_MOTION_DURATION},
    {"motionDistance", LNV_PROP_MOTION_DISTANCE},
    {"motionScale", LNV_PROP_MOTION_SCALE},
    {"motionBounce", LNV_PROP_MOTION_BOUNCE},
    {"motionStagger", LNV_PROP_MOTION_STAGGER},
    {"textPaint", LNV_PROP_TEXT_PAINT},
    {"textOutlineWidth", LNV_PROP_TEXT_OUTLINE_WIDTH},
    {"textOutlineColor", LNV_PROP_TEXT_OUTLINE_COLOR},
    {"textReveal", LNV_PROP_TEXT_REVEAL},
    {"textRevealMode", LNV_PROP_TEXT_REVEAL_MODE},
    {"textRestColor", LNV_PROP_TEXT_REST_COLOR},
    {"marquee", LNV_PROP_MARQUEE},
    {"marqueeSpeed", LNV_PROP_MARQUEE_SPEED},
    {"marqueeGap", LNV_PROP_MARQUEE_GAP},
    {"playing", LNV_PROP_PLAYING},
    {"playbackSpeed", LNV_PROP_PLAYBACK_SPEED},
    {"sticky", LNV_PROP_STICKY},
    {"stickyOffset", LNV_PROP_STICKY_OFFSET},
    {"glassGroup", LNV_PROP_GLASS_GROUP},
    {"glassMerge", LNV_PROP_GLASS_MERGE},
    {"glassStyle", LNV_PROP_GLASS_STYLE},
    {"glassPointerLight", LNV_PROP_GLASS_POINTER_LIGHT},
    {"controller", LNV_PROP_CONTROLLER},
    {"renderMode", LNV_PROP_RENDER_MODE},
    {"msaaSamples", LNV_PROP_MSAA_SAMPLES},
    {"autocorrect", LNV_PROP_AUTOCORRECT},
    {"enterKey", LNV_PROP_ENTER_KEY},
    {"keyboard", LNV_PROP_KEYBOARD},
    {"translateX", LNV_PROP_TRANSLATE_X},
    {"translateY", LNV_PROP_TRANSLATE_Y},
    {"rotate", LNV_PROP_ROTATE},
    {"scale", LNV_PROP_SCALE},
    {"rotateX", LNV_PROP_ROTATE_X},
    {"rotateY", LNV_PROP_ROTATE_Y},
    {"perspective", LNV_PROP_PERSPECTIVE},
    {"pointerTilt", LNV_PROP_POINTER_TILT},
};

/* Events of the UI itself; those that a widget declares in its metadata are in lnv_meta_events_. */
static const LnvMetaEvent_ lnv_uireg_core_events_[] = {
    {"onPointerDown", LNV_UI_EVENT_POINTER_DOWN, LNV_ROUTING_TUNNEL_BUBBLE},
    {"onPointerUp", LNV_UI_EVENT_POINTER_UP, LNV_ROUTING_TUNNEL_BUBBLE},
    {"onPointerMove", LNV_UI_EVENT_POINTER_MOVE, LNV_ROUTING_TUNNEL_BUBBLE},
    {"onPointerWheel", LNV_UI_EVENT_POINTER_WHEEL, LNV_ROUTING_TUNNEL_BUBBLE},
    {"onPointerCancel", LNV_UI_EVENT_POINTER_CANCEL, LNV_ROUTING_TUNNEL_BUBBLE},
    {"onPointerEnter", LNV_UI_EVENT_POINTER_ENTER, LNV_ROUTING_DIRECT},
    {"onPointerLeave", LNV_UI_EVENT_POINTER_LEAVE, LNV_ROUTING_DIRECT},
    {"onKeyDown", LNV_UI_EVENT_KEY_DOWN, LNV_ROUTING_TUNNEL_BUBBLE},
    {"onKeyUp", LNV_UI_EVENT_KEY_UP, LNV_ROUTING_TUNNEL_BUBBLE},
    {"onTextInput", LNV_UI_EVENT_TEXT_INPUT, LNV_ROUTING_TUNNEL_BUBBLE},
    {"onTextEditing", LNV_UI_EVENT_TEXT_EDITING, LNV_ROUTING_TUNNEL_BUBBLE},
    {"onFocusGained", LNV_UI_EVENT_FOCUS_GAINED, LNV_ROUTING_DIRECT},
    {"onFocusLost", LNV_UI_EVENT_FOCUS_LOST, LNV_ROUTING_DIRECT},
    {"onDoubleClick", LNV_UI_EVENT_DOUBLE_CLICK, LNV_ROUTING_BUBBLE},
    {"onLongPress", LNV_UI_EVENT_LONG_PRESS, LNV_ROUTING_BUBBLE},
    {"onDragStart", LNV_UI_EVENT_DRAG_START, LNV_ROUTING_BUBBLE},
    {"onDragMove", LNV_UI_EVENT_DRAG_MOVE, LNV_ROUTING_BUBBLE},
    {"onDragEnd", LNV_UI_EVENT_DRAG_END, LNV_ROUTING_BUBBLE},
    {"onValueChanged", LNV_UI_EVENT_VALUE_CHANGED, LNV_ROUTING_BUBBLE},
    {"onPropertyChanged", LNV_UI_EVENT_PROPERTY_CHANGED, LNV_ROUTING_DIRECT},
    {"onTimer", LNV_UI_EVENT_TIMER, LNV_ROUTING_DIRECT},
    {"onPopupClosed", LNV_UI_EVENT_POPUP_CLOSED, LNV_ROUTING_DIRECT},
    {"onKeyChordPending", LNV_UI_EVENT_KEY_CHORD_PENDING, LNV_ROUTING_DIRECT},
    {"onKeyChordCancelled", LNV_UI_EVENT_KEY_CHORD_CANCELLED, LNV_ROUTING_DIRECT},
};

static uint32_t lnv_uireg_lookup_map_(const LnvUiBuiltinIdMap_ *map, size_t count, const char *name)
{
    size_t i;
    for (i = 0u; i < count; ++i) {
        if (strcmp(map[i].name, name) == 0) return map[i].id;
    }
    return 0u;
}

const LnvUiClassEntry_ *lnv_uireg_class_by_id_(const LnvUi *ui, LnvWidgetClassId id)
{
    size_t i;
    for (i = 0u; i < ui->classes.count; ++i) {
        const LnvUiClassEntry_ *c = *LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, i);
        if (c->id == id) return c;
    }
    return NULL;
}

bool lnv_ui_leaves_as_it_is_(const LnvWidgetSelf *self)
{
    (void)self;
    return true;
}

const LnvUiClassHooks_ lnv_hooks_leave_ = LNV_UI_LEAVE_HOOKS_(lnv_ui_leaves_as_it_is_);

void lnv_uireg_set_hooks_(LnvUi *ui, LnvWidgetClassId id, const LnvUiClassHooks_ *hooks)
{
    const LnvUiClassEntry_ *c = lnv_uireg_class_by_id_(ui, id);
    if (c != NULL) (*LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, c->slot))->hooks = hooks;
}

void lnv_uireg_set_fonts_changed_(LnvUi *ui, LnvWidgetClassId id, void (*fonts_changed)(LnvUi *ui, const LnvUiNode_ *n))
{
    const LnvUiClassEntry_ *c = lnv_uireg_class_by_id_(ui, id);
    if (c != NULL) (*LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, c->slot))->fonts_changed = fonts_changed;
}

void lnv_uireg_set_project_(LnvUi *ui, LnvWidgetClassId id, const LnvUiProject_ *project)
{
    const LnvUiClassEntry_ *c = lnv_uireg_class_by_id_(ui, id);
    if (c != NULL) (*LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, c->slot))->project = project;
}

void lnv_uireg_set_ground_(LnvUi *ui, LnvWidgetClassId id, LnvUiGroundFn_ ground)
{
    const LnvUiClassEntry_ *c = lnv_uireg_class_by_id_(ui, id);
    if (c != NULL) (*LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, c->slot))->ground = ground;
}

void lnv_uireg_set_touch_part_(LnvUi *ui, LnvWidgetClassId id,
                               bool (*touch_part)(const LnvUi *ui, const LnvUiNode_ *n, LnvVec2 at, LnvUiTouchPart_ *out))
{
    const LnvUiClassEntry_ *c = lnv_uireg_class_by_id_(ui, id);
    if (c != NULL) (*LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, c->slot))->touch_part = touch_part;
}

void lnv_uireg_set_child_sem_(LnvUi *ui, LnvWidgetClassId id, const LnvUiChildSemHooks_ *child_sem)
{
    const LnvUiClassEntry_ *c = lnv_uireg_class_by_id_(ui, id);
    if (c != NULL) (*LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, c->slot))->child_sem = child_sem;
}

void lnv_uireg_set_pinches_(LnvUi *ui, LnvWidgetClassId id)
{
    const LnvUiClassEntry_ *c = lnv_uireg_class_by_id_(ui, id);
    if (c != NULL) (*LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, c->slot))->pinches = true;
}

const LnvUiClassEntry_ *lnv_uireg_class_by_slot_(const LnvUi *ui, uint32_t slot)
{
    if (slot >= ui->classes.count) return NULL;
    return *LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, slot);
}

LnvWidgetClassId lnv_ui_kind_(const LnvUi *ui, const LnvUiNode_ *n)
{
    const LnvUiClassEntry_ *cls = n != NULL ? lnv_uireg_class_by_slot_(ui, n->class_slot) : NULL;
    return cls != NULL ? cls->kind : 0u;
}

void *lnv_ui_state_(const LnvUiNode_ *n, const LnvUiClassEntry_ *cls)
{
    return n->widget_state != NULL && cls->own_state_size > 0u ? (char *)n->widget_state + cls->own_state_at : NULL;
}

const LnvUiClassEntry_ *lnv_ui_extended_(const LnvUi *ui, const LnvUiClassEntry_ *cls)
{
    return *LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, cls->base_slot);
}

const LnvUiClassEntry_ *lnv_ui_level_(const LnvUi *ui, const LnvUiClassEntry_ *cls, uint32_t callback)
{
    while (cls->extends && (cls->own_cb & callback) == 0u) cls = lnv_ui_extended_(ui, cls);
    return cls;
}

void *lnv_ui_builtin_state_(const LnvUi *ui, const LnvUiNode_ *n, LnvWidgetClassId id)
{
    return lnv_ui_kind_(ui, n) == id ? n->widget_state : NULL;
}

void lnv_ui_self_(const LnvUi *ui, const LnvUiNode_ *n, const LnvUiClassEntry_ *cls, uint32_t callback, LnvWidgetSelf *out)
{
    out->ui = ui->self_mut;
    out->node = n->self_handle;
    out->state = lnv_ui_state_(n, lnv_ui_level_(ui, cls, callback));
}

const LnvUiClassEntry_ *lnv_uireg_class_by_name_(const LnvUi *ui, const char *name)
{
    size_t i;
    for (i = 0u; i < ui->classes.count; ++i) {
        const LnvUiClassEntry_ *c = *LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, i);
        if (strcmp(c->name, name) == 0) return c;
    }
    return NULL;
}

bool lnv_uireg_class_is_a_(const LnvUi *ui, uint32_t derived_slot, uint32_t base_slot)
{
    uint32_t cur = derived_slot;
    uint32_t guard = 0u;
    while (cur != UINT32_MAX && cur < ui->classes.count && guard++ < LNV_UI_MAX_CLASS_LEVELS) {
        const LnvUiClassEntry_ *c;
        if (cur == base_slot) return true;
        c = *LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, cur);
        cur = c->base_slot;
    }
    return false;
}

bool lnv_ui_class_at_(const LnvUi *ui, uint32_t index, LnvUiClassView_ *out)
{
    const LnvUiClassEntry_ *c = lnv_uireg_class_by_slot_(ui, index);
    memset(out, 0, sizeof(*out));
    if (c == NULL) return false;
    out->id = c->id;
    out->name = c->name;
    out->base = c->base_slot;
    out->content = c->content;
    out->focusable = c->focusable;
    out->props = c->own_props;
    out->prop_count = c->own_prop_count;
    out->attached = c->attached_props;
    out->attached_count = c->attached_prop_count;
    out->events = c->own_events;
    out->event_count = c->own_event_count;
    return true;
}

const char *lnv_ui_event_name_(const LnvUi *ui, LnvUiEventType type, uint32_t *out_routing)
{
    const LnvUiEventEntry_ *e = lnv_uireg_event_by_id_(ui, type);
    if (e == NULL) return NULL;
    *out_routing = e->routing;
    return e->name;
}

LnvWidgetContent lnv_ui_class_content_(const LnvUi *ui, LnvWidgetClassId id)
{
    const LnvUiClassEntry_ *c = lnv_uireg_class_by_id_(ui, id);
    return c != NULL ? c->content : LNV_CONTENT_NONE;
}

const LnvUiPropEntry_ *lnv_uireg_prop_by_slot_(const LnvUi *ui, uint32_t slot)
{
    if (slot >= ui->props.count) return NULL;
    return *LNV_VEC_AT(&ui->props, LnvUiPropEntry_ *, slot);
}

const LnvUiPropEntry_ *lnv_uireg_prop_by_id_(const LnvUi *ui, LnvPropId id)
{
    size_t i;
    if (id < LNV_UI_BUILTIN_PROP_TABLE_SIZE) {
        uint32_t slot = ui->builtin_prop_slots[id];
        if (slot != UINT32_MAX && slot < ui->props.count) {
            return *LNV_VEC_AT(&ui->props, LnvUiPropEntry_ *, slot);
        }
        return NULL;
    }
    for (i = 0u; i < ui->props.count; ++i) {
        const LnvUiPropEntry_ *p = *LNV_VEC_AT(&ui->props, LnvUiPropEntry_ *, i);
        if (p->id == id) return p;
    }
    return NULL;
}

const LnvUiPropEntry_ *lnv_uireg_prop_by_name_(const LnvUi *ui, const char *name)
{
    size_t i;
    for (i = 0u; i < ui->props.count; ++i) {
        const LnvUiPropEntry_ *p = *LNV_VEC_AT(&ui->props, LnvUiPropEntry_ *, i);
        if (strcmp(p->name, name) == 0) return p;
    }
    return NULL;
}

static const LnvUiEventEntry_ *lnv_uireg_event_by_name_(const LnvUi *ui, const char *name)
{
    size_t i;
    for (i = 0u; i < ui->events.count; ++i) {
        const LnvUiEventEntry_ *e = LNV_VEC_AT(&ui->events, LnvUiEventEntry_, i);
        if (strcmp(e->name, name) == 0) return e;
    }
    return NULL;
}

const LnvUiEventEntry_ *lnv_uireg_event_by_id_(const LnvUi *ui, LnvUiEventType id)
{
    size_t i;
    for (i = 0u; i < ui->events.count; ++i) {
        const LnvUiEventEntry_ *e = LNV_VEC_AT(&ui->events, LnvUiEventEntry_, i);
        if (e->id == id) return e;
    }
    return NULL;
}

bool lnv_uireg_class_has_prop_(const LnvUi *ui, uint32_t class_slot, LnvPropId prop_id)
{
    uint32_t cur = class_slot;
    uint32_t guard = 0u;
    while (cur != UINT32_MAX && cur < ui->classes.count && guard < LNV_UI_MAX_CLASS_LEVELS) {
        const LnvUiClassEntry_ *c = *LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, cur);
        uint32_t i;
        for (i = 0u; i < c->own_prop_count; ++i) {
            if (c->own_props[i] == prop_id) return true;
        }
        cur = c->base_slot;
        guard++;
    }
    return false;
}

bool lnv_uireg_class_has_attached_(const LnvUi *ui, uint32_t class_slot, LnvPropId prop_id)
{
    uint32_t cur = class_slot;
    uint32_t guard = 0u;
    while (cur != UINT32_MAX && cur < ui->classes.count && guard < LNV_UI_MAX_CLASS_LEVELS) {
        const LnvUiClassEntry_ *c = *LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, cur);
        uint32_t i;
        for (i = 0u; i < c->attached_prop_count; ++i) {
            if (c->attached_props[i] == prop_id) return true;
        }
        cur = c->base_slot;
        guard++;
    }
    return false;
}

static void lnv_uireg_free_prop_entry_(LnvUi *ui, LnvUiPropEntry_ *p)
{
    uint32_t i;
    lnv_uival_strfree_(ui->alloc, p->name);
    lnv_uival_free_(ui, &p->default_val);
    if (p->value_names != NULL) {
        for (i = 0u; i < p->value_name_count; ++i) {
            lnv_uival_strfree_(ui->alloc, p->value_names[i]);
        }
        lnv_free(ui->alloc, p->value_names, (size_t)p->value_name_count * sizeof(char *), LNV_ALIGNOF(char *));
    }
    if (p->value_names_const != NULL) {
        lnv_free(ui->alloc, p->value_names_const, (size_t)p->value_name_count * sizeof(const char *),
                 LNV_ALIGNOF(const char *));
    }
    memset(p, 0, sizeof(*p));
}

static LnvResult lnv_uireg_add_event_(LnvUi *ui, const char *name, uint32_t routing, LnvUiEventType forced_id,
                                      LnvUiEventType *out_id)
{
    LnvUiEventEntry_ ent;
    const LnvUiEventEntry_ *existing;
    if (name == NULL || name[0] == '\0' || routing > LNV_ROUTING_TUNNEL_BUBBLE) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "lnv_ui_register_event: invalid name or routing");
    }
    existing = lnv_uireg_event_by_name_(ui, name);
    if (existing != NULL) {
        if (existing->routing != routing) {
            return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT, "event '%s' routing conflicts with existing definition", name);
        }
        if (out_id != NULL) *out_id = existing->id;
        return LNV_ERR_ALREADY_EXISTS;
    }
    memset(&ent, 0, sizeof(ent));
    ent.id = forced_id != 0u ? forced_id : ui->next_custom_event_id++;
    ent.name = lnv_uival_strdup_(ui->alloc, name, strlen(name));
    if (ent.name == NULL) return LNV_ERR_OUT_OF_MEMORY;
    ent.routing = routing;
    if (lnv_vec_push(&ui->events, &ent) != LNV_OK) {
        lnv_uival_strfree_(ui->alloc, ent.name);
        return LNV_ERR_OUT_OF_MEMORY;
    }
    if (out_id != NULL) *out_id = ent.id;
    return LNV_OK;
}

static bool lnv_uireg_prop_matches_(const LnvUiPropEntry_ *prev, const LnvPropertyDesc *desc)
{
    uint32_t i;
    if (prev->type != desc->type) return false;
    if (((prev->flags & LNV_PROP_ATTACHED) != 0u) != ((desc->flags & LNV_PROP_ATTACHED) != 0u)) return false;
    if (prev->value_name_count != desc->value_name_count) return false;
    for (i = 0u; i < prev->value_name_count; ++i) {
        if (desc->value_names == NULL || desc->value_names[i] == NULL) return false;
        if (strcmp(prev->value_names[i], desc->value_names[i]) != 0) return false;
    }
    return true;
}

/* The short tables are the beginning of LnvWidgetCallbacks, member by member: the same place, and (for the compiler to complain
 * about in the second half) the same type. */
#define LNV_UIREG_SAME_(type, member)                                                               \
    typedef char lnv_uireg_##type##member                                                           \
        [offsetof(type, member) == offsetof(LnvWidgetCallbacks, member) &&                          \
                 sizeof(0 ? ((type *)0)->member : ((LnvWidgetCallbacks *)0)->member) != 0u          \
             ? 1                                                                                    \
             : -1]
LNV_UIREG_SAME_(LnvUiCallbacksSem_, size);
LNV_UIREG_SAME_(LnvUiCallbacksSem_, init);
LNV_UIREG_SAME_(LnvUiCallbacksSem_, fini);
LNV_UIREG_SAME_(LnvUiCallbacksSem_, measure);
LNV_UIREG_SAME_(LnvUiCallbacksSem_, arrange);
LNV_UIREG_SAME_(LnvUiCallbacksSem_, draw);
LNV_UIREG_SAME_(LnvUiCallbacksSem_, event);
LNV_UIREG_SAME_(LnvUiCallbacksSem_, semantics);
LNV_UIREG_SAME_(LnvUiCallbacksSem_, property_changed);
LNV_UIREG_SAME_(LnvUiCallbacksSem_, hit_test);
LNV_UIREG_SAME_(LnvUiCallbacksSem_, semantic_virtual_children);
LNV_UIREG_SAME_(LnvUiCallbacksSem_, semantic_info);
LNV_UIREG_SAME_(LnvUiCallbacksSem_, semantic_action);
LNV_UIREG_SAME_(LnvUiCallbacksSem_, semantic_focused_sub_id);
LNV_UIREG_SAME_(LnvUiCallbacksSem_, semantic_hit_test_sub_id);
LNV_UIREG_SAME_(LnvUiCallbacksShort_, size);
LNV_UIREG_SAME_(LnvUiCallbacksShort_, init);
LNV_UIREG_SAME_(LnvUiCallbacksShort_, fini);
LNV_UIREG_SAME_(LnvUiCallbacksShort_, measure);
LNV_UIREG_SAME_(LnvUiCallbacksShort_, arrange);
LNV_UIREG_SAME_(LnvUiCallbacksShort_, draw);
LNV_UIREG_SAME_(LnvUiCallbacksShort_, event);
LNV_UIREG_SAME_(LnvUiCallbacksShort_, semantics);
LNV_UIREG_SAME_(LnvUiCallbacksShort_, property_changed);
LNV_UIREG_SAME_(LnvUiCallbacksShort_, hit_test);
#undef LNV_UIREG_SAME_

static void lnv_uireg_merge_callbacks_(LnvWidgetCallbacks *dst, const LnvWidgetCallbacks *base,
                                       const LnvWidgetCallbacks *over)
{
    memset(dst, 0, sizeof(*dst));
    dst->size = (uint32_t)sizeof(LnvWidgetCallbacks);
    if (base != NULL) *dst = *base;
    if (over != NULL) {
        /* From `init` on there are only pointers to functions, as many as `size` says. */
        size_t at = offsetof(LnvWidgetCallbacks, init);
        size_t end = over->size < sizeof(*dst) ? over->size : sizeof(*dst);
        for (; at + sizeof(void (*)(void)) <= end; at += sizeof(void (*)(void))) {
            void (*fn)(void);
            memcpy(&fn, (const char *)over + at, sizeof(fn));
            if (fn != NULL) memcpy((char *)dst + at, &fn, sizeof(fn));
        }
    }
}

static void lnv_uireg_free_class_defaults_(LnvUi *ui, LnvUiClassEntry_ *c)
{
    uint32_t k;
    if (c->prop_defaults != NULL) {
        for (k = 0u; k < c->prop_default_count; ++k) {
            lnv_uival_free_(ui, &c->prop_defaults[k].value);
        }
        lnv_free(ui->alloc, c->prop_defaults, (size_t)c->prop_default_cap * sizeof(LnvUiClassPropDefault_),
                 LNV_ALIGNOF(LnvUiClassPropDefault_));
        c->prop_defaults = NULL;
    }
    c->prop_default_count = 0u;
    c->prop_default_cap = 0u;
    lnv_theme_release(c->default_rules);
    c->default_rules = NULL;
}

static void lnv_uireg_free_class_events_(LnvUi *ui, LnvUiClassEntry_ *c)
{
    if (c->own_events == NULL) return;
    lnv_free(ui->alloc, c->own_events, (size_t)c->own_event_count * sizeof(LnvUiEventType), LNV_ALIGNOF(LnvUiEventType));
    c->own_events = NULL;
}

static LnvResult lnv_uireg_add_class_default_(LnvUi *ui, LnvUiClassEntry_ *c, const LnvUiPropEntry_ *prev,
                                              const LnvValue *def_val)
{
    LnvValue prev_pub;
    LnvResult r;
    LnvUiStoredVal_ sv;
    lnv_uival_materialize_(ui, &prev->default_val, &prev_pub);
    if (lnv_uival_pub_equals_(&prev_pub, def_val)) return LNV_OK;
    r = lnv_uival_validate_(ui, prev, def_val);
    if (r != LNV_OK) return r;
    memset(&sv, 0, sizeof(sv));
    r = lnv_uival_copy_in_(ui, def_val, &sv);
    if (r != LNV_OK) return r;
    if (c->prop_default_count >= c->prop_default_cap) {
        uint32_t new_cap = c->prop_default_cap == 0u ? 2u : c->prop_default_cap * 2u;
        size_t old_bytes = (size_t)c->prop_default_cap * sizeof(LnvUiClassPropDefault_);
        size_t new_bytes = (size_t)new_cap * sizeof(LnvUiClassPropDefault_);
        LnvUiClassPropDefault_ *np = (LnvUiClassPropDefault_ *)lnv_realloc(
            ui->alloc, c->prop_defaults, old_bytes, new_bytes, LNV_ALIGNOF(LnvUiClassPropDefault_));
        if (np == NULL) {
            lnv_uival_free_(ui, &sv);
            return LNV_ERR_OUT_OF_MEMORY;
        }
        c->prop_defaults = np;
        c->prop_default_cap = new_cap;
    }
    c->prop_defaults[c->prop_default_count].prop_id = prev->id;
    c->prop_defaults[c->prop_default_count].value = sv;
    c->prop_default_count++;
    if (prev->id == LNV_PROP_ACCESSIBLE_HIDDEN && sv.type == LNV_VALUE_ENUM &&
        sv.u.bits != LNV_PROP_ACCESSIBLE_HIDDEN_NONE) {
        ui->sem_any_hidden = true;
    }
    return LNV_OK;
}

/* Undoes a registration that failed part way: frees what `cls` owns, removes the properties and events this call
   appended (newest first) and gives back the ids it took, so the registry is exactly as before the call. */
typedef struct LnvUiRegMark_ {
    size_t props, events, inheritable;
    LnvWidgetClassId next_widget;
    LnvPropId next_prop;
    LnvUiEventType next_event;
} LnvUiRegMark_;

static void lnv_uireg_rollback_(LnvUi *ui, LnvUiClassEntry_ *cls, uint32_t own_cnt, uint32_t att_cnt,
                                const LnvUiRegMark_ *mark)
{
    while (ui->props.count > mark->props) {
        LnvUiPropEntry_ *last = *LNV_VEC_AT(&ui->props, LnvUiPropEntry_ *, ui->props.count - 1u);
        if (last->id < LNV_UI_BUILTIN_PROP_TABLE_SIZE) ui->builtin_prop_slots[last->id] = UINT32_MAX;
        lnv_uireg_free_prop_entry_(ui, last);
        lnv_free(ui->alloc, last, sizeof(LnvUiPropEntry_), LNV_ALIGNOF(LnvUiPropEntry_));
        ui->props.count--;
    }
    ui->inheritable_props.count = mark->inheritable;
    while (ui->events.count > mark->events) {
        LnvUiEventEntry_ *last = LNV_VEC_AT(&ui->events, LnvUiEventEntry_, ui->events.count - 1u);
        lnv_uival_strfree_(ui->alloc, last->name);
        ui->events.count--;
    }
    ui->next_custom_widget_id = mark->next_widget;
    ui->next_custom_prop_id = mark->next_prop;
    ui->next_custom_event_id = mark->next_event;
    lnv_uireg_free_class_defaults_(ui, cls);
    if (cls->own_props != NULL) {
        lnv_free(ui->alloc, cls->own_props, (size_t)own_cnt * sizeof(LnvPropId), LNV_ALIGNOF(LnvPropId));
    }
    if (cls->attached_props != NULL) {
        lnv_free(ui->alloc, cls->attached_props, (size_t)att_cnt * sizeof(LnvPropId), LNV_ALIGNOF(LnvPropId));
    }
    lnv_uireg_free_class_events_(ui, cls);
    lnv_uival_strfree_(ui->alloc, cls->name);
    memset(cls, 0, sizeof(*cls));
}

static void lnv_uireg_mark_(const LnvUi *ui, LnvUiRegMark_ *mark)
{
    mark->props = ui->props.count;
    mark->events = ui->events.count;
    mark->inheritable = ui->inheritable_props.count;
    mark->next_widget = ui->next_custom_widget_id;
    mark->next_prop = ui->next_custom_prop_id;
    mark->next_event = ui->next_custom_event_id;
}

/* Puts a class into the registry whose description has been checked: that of a built-in widget by metagen, that of an application by
 * lnv_uireg_check_. `cls` has what does not come from `desc`, such as the state; `fill` completes a property. Undoes everything since
 * `mark` if it fails. */
static LnvResult lnv_uireg_add_class_(LnvUi *ui, const LnvMetaClassDesc_ *desc, const LnvWidgetCallbacks *callbacks,
                                      LnvUiClassEntry_ *cls, const LnvUiRegMark_ *mark, void (*fill)(LnvPropertyDesc *pd))
{
    const LnvUiClassEntry_ *base_cls = NULL;
    LnvUiClassEntry_ *heap_cls;
    uint32_t i, own_cnt = 0u, att_cnt = 0u;
    LnvResult r = LNV_ERR_OUT_OF_MEMORY;

    for (i = 0u; i < desc->property_count; ++i) {
        if (desc->properties[i].flags & LNV_PROP_ATTACHED) att_cnt++;
        else own_cnt++;
    }
    if (desc->base != NULL) base_cls = lnv_uireg_class_by_name_(ui, desc->base); /* there is one: only Node has none */
    cls->slot = (uint32_t)ui->classes.count;
    if (!cls->extends || cls->kind == 0u) cls->kind = cls->id;
    cls->name = lnv_uival_strdup_(ui->alloc, desc->name, strlen(desc->name));
    if (cls->name == NULL) goto fail;
    cls->base_slot = base_cls != NULL ? base_cls->slot : UINT32_MAX;
    cls->levels = base_cls != NULL ? (uint8_t)(base_cls->levels + 1u) : 1u;
    cls->content = desc->content;
    cls->states = desc->states | (base_cls != NULL ? base_cls->states : 0u);
    cls->semantic_role = desc->semantic_role;
    cls->focusable = desc->focusable;
    lnv_uireg_merge_callbacks_(&cls->resolved_cb, base_cls != NULL ? &base_cls->resolved_cb : NULL, callbacks);

    if (own_cnt > 0u) {
        cls->own_props = (LnvPropId *)lnv_alloc(ui->alloc, (size_t)own_cnt * sizeof(LnvPropId), LNV_ALIGNOF(LnvPropId));
        if (cls->own_props == NULL) goto fail;
    }
    if (att_cnt > 0u) {
        cls->attached_props = (LnvPropId *)lnv_alloc(ui->alloc, (size_t)att_cnt * sizeof(LnvPropId), LNV_ALIGNOF(LnvPropId));
        if (cls->attached_props == NULL) goto fail;
    }

    /* Register properties. */
    for (i = 0u; i < desc->property_count; ++i) {
        const LnvPropertyDesc *pd = &desc->properties[i];
        LnvPropertyDesc filled; /* `pd` may point to it to the end */
        const LnvUiPropEntry_ *prev = lnv_uireg_prop_by_name_(ui, pd->name);
        LnvPropId pid;
        if (prev != NULL) {
            const bool upgrade = cls->id < LNV_UI_CUSTOM_ID_FIRST && prev->owner >= LNV_UI_CUSTOM_ID_FIRST;
            LnvUiPropEntry_ next_pe = *prev;
            /* Without a default of its own it has the one that is there. */
            r = LNV_ERR_INVALID_ARGUMENT;
            if (lnv_uireg_prop_matches_(prev, pd)) {
                if (upgrade) {
                    /* Built-in registration replaces custom flags/limits once the class commits (KI-2152). */
                    next_pe.flags = pd->flags;
                    next_pe.min_value = pd->min_value;
                    next_pe.max_value = pd->max_value;
                    next_pe.owner = cls->id;
                }
                r = pd->default_value.type != LNV_VALUE_NONE
                        ? lnv_uireg_add_class_default_(ui, cls, upgrade ? &next_pe : prev, &pd->default_value)
                        : LNV_OK;
                if (r == LNV_OK && upgrade && (pd->flags & LNV_PROP_INHERITS) != 0u &&
                    (prev->flags & LNV_PROP_INHERITS) == 0u) {
                    uint32_t pslot = prev->slot;
                    r = lnv_vec_push(&ui->inheritable_props, &pslot);
                }
            }
            if (r != LNV_OK) {
                if (r != LNV_ERR_OUT_OF_MEMORY) {
                    r = lnv_ui_fail_(ui, r, "lnv_ui_register_widget: '%s': property '%s' conflicts with the one of that name that there "
                                     "is already: other type, value_names or limits, or only one is attached", desc->name, pd->name);
                }
                goto fail;
            }
            pid = prev->id;
        } else {
            LnvUiPropEntry_ pe;
            uint32_t k;
            memset(&pe, 0, sizeof(pe));
            if (fill != NULL) {
                filled = *pd;
                fill(&filled);
                pd = &filled;
            }
            pid = lnv_uireg_lookup_map_(lnv_uireg_builtin_props_,
                                        sizeof(lnv_uireg_builtin_props_) / sizeof(lnv_uireg_builtin_props_[0]),
                                        pd->name);
            if (pid == 0u) pid = ui->next_custom_prop_id++;
            pe.id = pid;
            pe.slot = (uint32_t)ui->props.count;
            pe.name = lnv_uival_strdup_(ui->alloc, pd->name, strlen(pd->name));
            pe.type = pd->type;
            pe.flags = pd->flags;
            pe.owner = cls->id;
            pe.min_value = pd->min_value;
            pe.max_value = pd->max_value;
            if (pe.name == NULL) {
                r = LNV_ERR_OUT_OF_MEMORY;
            } else {
                r = LNV_OK;
                if (pd->value_name_count > 0u) {
                    size_t names_bytes = 0u, const_bytes = 0u;
                    if (lnv_mul_overflow_size((size_t)pd->value_name_count, sizeof(char *), &names_bytes) ||
                        lnv_mul_overflow_size((size_t)pd->value_name_count, sizeof(const char *), &const_bytes)) {
                        r = LNV_ERR_LIMIT_EXCEEDED;
                    } else {
                        /* value_name_count is the size both arrays are freed with: set it as soon as one exists. */
                        pe.value_names = (char **)lnv_alloc(ui->alloc, names_bytes, LNV_ALIGNOF(char *));
                        if (pe.value_names != NULL) {
                            memset(pe.value_names, 0, names_bytes);
                            pe.value_name_count = pd->value_name_count;
                            pe.value_names_const = (const char **)lnv_alloc(ui->alloc, const_bytes,
                                                                            LNV_ALIGNOF(const char *));
                        }
                        if (pe.value_names == NULL || pe.value_names_const == NULL) {
                            r = LNV_ERR_OUT_OF_MEMORY;
                        } else {
                            for (k = 0u; k < pd->value_name_count; ++k) {
                                pe.value_names[k] = lnv_uival_strdup_(ui->alloc, pd->value_names[k],
                                                                      strlen(pd->value_names[k]));
                                if (pe.value_names[k] == NULL) {
                                    r = LNV_ERR_OUT_OF_MEMORY;
                                    break;
                                }
                                pe.value_names_const[k] = pe.value_names[k];
                            }
                        }
                    }
                }
                if (r == LNV_OK) {
                    r = lnv_uival_copy_in_(ui, &pd->default_value, &pe.default_val);
                }
                if (r == LNV_OK) {
                    uint32_t pslot = pe.slot;
                    LnvPropFlags pflags = pe.flags;
                    LnvUiPropEntry_ *heap_pe = (LnvUiPropEntry_ *)lnv_alloc(ui->alloc, sizeof(LnvUiPropEntry_),
                                                                            LNV_ALIGNOF(LnvUiPropEntry_));
                    if (heap_pe == NULL) {
                        r = LNV_ERR_OUT_OF_MEMORY;
                    } else {
                        *heap_pe = pe;
                        r = lnv_vec_push(&ui->props, &heap_pe);
                        if (r == LNV_OK) {
                            /* ui->props owns the entry now; the rollback frees it from there. */
                            memset(&pe, 0, sizeof(pe));
                            if (pid < LNV_UI_BUILTIN_PROP_TABLE_SIZE) ui->builtin_prop_slots[pid] = pslot;
                            if ((pflags & LNV_PROP_INHERITS) != 0u) r = lnv_vec_push(&ui->inheritable_props, &pslot);
                        } else {
                            lnv_free(ui->alloc, heap_pe, sizeof(LnvUiPropEntry_), LNV_ALIGNOF(LnvUiPropEntry_));
                        }
                    }
                }
            }
            if (r != LNV_OK) {
                lnv_uireg_free_prop_entry_(ui, &pe);
                goto fail;
            }
        }
        if (pd->flags & LNV_PROP_ATTACHED) cls->attached_props[cls->attached_prop_count++] = pid;
        else cls->own_props[cls->own_prop_count++] = pid;
    }

    r = LNV_ERR_OUT_OF_MEMORY;
    heap_cls = (LnvUiClassEntry_ *)lnv_alloc(ui->alloc, sizeof(LnvUiClassEntry_), LNV_ALIGNOF(LnvUiClassEntry_));
    if (heap_cls == NULL) goto fail;
    *heap_cls = *cls;
    if (lnv_vec_push(&ui->classes, &heap_cls) != LNV_OK) {
        lnv_free(ui->alloc, heap_cls, sizeof(LnvUiClassEntry_), LNV_ALIGNOF(LnvUiClassEntry_));
        goto fail;
    }
    if (cls->id < LNV_UI_CUSTOM_ID_FIRST) {
        for (i = 0u; i < desc->property_count; ++i) {
            const LnvPropertyDesc *pd = &desc->properties[i];
            const LnvUiPropEntry_ *prev = lnv_uireg_prop_by_name_(ui, pd->name);
            if (prev != NULL && prev->owner >= LNV_UI_CUSTOM_ID_FIRST) {
                LnvUiPropEntry_ *mut_prev = *LNV_VEC_AT(&ui->props, LnvUiPropEntry_ *, prev->slot);
                if ((mut_prev->flags & LNV_PROP_INHERITS) != 0u && (pd->flags & LNV_PROP_INHERITS) == 0u) {
                    size_t k;
                    for (k = 0u; k < ui->inheritable_props.count; ++k) {
                        if (*LNV_VEC_AT(&ui->inheritable_props, uint32_t, k) == mut_prev->slot) {
                            ui->inheritable_props.count--;
                            if (k < ui->inheritable_props.count) {
                                *LNV_VEC_AT(&ui->inheritable_props, uint32_t, k) =
                                    *LNV_VEC_AT(&ui->inheritable_props, uint32_t, ui->inheritable_props.count);
                            }
                            break;
                        }
                    }
                }
                mut_prev->flags = pd->flags;
                mut_prev->min_value = pd->min_value;
                mut_prev->max_value = pd->max_value;
                mut_prev->owner = cls->id;
            }
        }
    }
    ui->registry_version++;
    ui->style_gc_needed = true;
    return LNV_OK;

fail:
    lnv_uireg_rollback_(ui, cls, own_cnt, att_cnt, mark);
    return r;
}

LNV_STATIC_ASSERT(sizeof(LnvMetaClassDesc_) == offsetof(LnvWidgetClassDesc, flags) &&
                      offsetof(LnvMetaClassDesc_, callbacks) == offsetof(LnvWidgetClassDesc, callbacks) &&
                      offsetof(LnvMetaClassDesc_, state_align) == offsetof(LnvWidgetClassDesc, state_align),
                  "LnvMetaClassDesc_ is the beginning of LnvWidgetClassDesc");

static uint32_t lnv_uireg_cb_mask_(const LnvWidgetCallbacks *cb);

LnvResult lnv_uireg_register_builtin_class_(LnvUi *ui, const LnvMetaClassDesc_ *meta, const void *callbacks, size_t state_size,
                                            size_t state_align)
{
    LnvUiClassEntry_ cls;
    LnvUiRegMark_ mark;
    const LnvUiClassEntry_ *base = NULL;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && meta != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_register_widget_builtin");
    if (r != LNV_OK) return r;
    /* No mistake: a class of the application registers what it is based on, and somebody else may have done so before. */
    if (lnv_uireg_class_by_name_(ui, meta->name) != NULL) return LNV_ERR_ALREADY_EXISTS;
    lnv_uireg_mark_(ui, &mark);
    memset(&cls, 0, sizeof(cls));
    cls.id = lnv_uireg_lookup_map_(lnv_uireg_builtin_widgets_, sizeof(lnv_uireg_builtin_widgets_) / sizeof(lnv_uireg_builtin_widgets_[0]),
                                   meta->name);
    cls.state_size = cls.own_state_size = state_size;
    cls.state_align = state_align;
    if (meta->base != NULL) base = lnv_uireg_class_by_name_(ui, meta->base);
    if (base != NULL && base->state_size > 0u) {
        size_t align = state_align != 0u ? state_align : 16u;
        cls.extends = true;
        cls.kind = base->kind;
        cls.own_cb = lnv_uireg_cb_mask_((const LnvWidgetCallbacks *)callbacks);
        cls.hooks = base->hooks;
        cls.fonts_changed = base->fonts_changed;
        cls.touch_part = base->touch_part;
        cls.pinches = base->pinches;
        cls.project = base->project;
        cls.ground = base->ground;
        cls.child_sem = base->child_sem;
        cls.uses_builtin_strs = base->uses_builtin_strs;
        cls.uses_date_style = base->uses_date_style;
        if (state_size == 0u) {
            cls.state_size = base->state_size;
            cls.state_align = base->state_align;
        } else {
            size_t at = (base->state_size + align - 1u) & ~(align - 1u);
            cls.own_state_at = at;
            cls.state_size = at + state_size;
            cls.state_align = align > base->state_align ? align : base->state_align;
        }
    }
    cls.abstract_class = cls.id == LNV_WIDGET_NODE || cls.id == LNV_WIDGET_CONTROL || cls.id == LNV_WIDGET_SCROLL_AREA;
    cls.uses_date_style = cls.uses_date_style || cls.id == LNV_WIDGET_CALENDAR || cls.id == LNV_WIDGET_DATE_TIME_PICKER;
    cls.uses_builtin_strs = cls.uses_builtin_strs || cls.uses_date_style || cls.id == LNV_WIDGET_TEXT_FIELD ||
                            cls.id == LNV_WIDGET_TEXT_AREA || cls.id == LNV_WIDGET_COMBO_BOX ||
                            cls.id == LNV_WIDGET_TOAST || cls.id == LNV_WIDGET_SPIN_BOX ||
                            cls.id == LNV_WIDGET_COLOR_PICKER || cls.id == LNV_WIDGET_TOOL_BAR ||
                            cls.id == LNV_WIDGET_COMMAND_PALETTE;
    return lnv_uireg_add_class_(ui, meta, (const LnvWidgetCallbacks *)callbacks, &cls, &mark, NULL);
}

LnvResult lnv_uireg_init_(LnvUi *ui)
{
    const size_t core_events = sizeof(lnv_uireg_core_events_) / sizeof(lnv_uireg_core_events_[0]);
    size_t i;
    LnvResult r;
    lnv_vec_init(&ui->classes, ui->alloc, sizeof(LnvUiClassEntry_ *), LNV_ALIGNOF(LnvUiClassEntry_ *));
    lnv_vec_init(&ui->props, ui->alloc, sizeof(LnvUiPropEntry_ *), LNV_ALIGNOF(LnvUiPropEntry_ *));
    lnv_vec_init(&ui->inheritable_props, ui->alloc, sizeof(uint32_t), LNV_ALIGNOF(uint32_t));
    lnv_vec_init(&ui->events, ui->alloc, sizeof(LnvUiEventEntry_), LNV_ALIGNOF(LnvUiEventEntry_));
    for (i = 0u; i < LNV_UI_BUILTIN_PROP_TABLE_SIZE; ++i) ui->builtin_prop_slots[i] = UINT32_MAX;
    ui->next_custom_widget_id = LNV_UI_CUSTOM_ID_FIRST;
    ui->next_custom_prop_id = LNV_UI_CUSTOM_ID_FIRST;
    ui->next_custom_event_id = LNV_UI_CUSTOM_ID_FIRST;

    for (i = 0u; i < core_events + lnv_meta_event_count_; ++i) {
        const LnvMetaEvent_ *e = i < core_events ? &lnv_uireg_core_events_[i] : &lnv_meta_events_[i - core_events];
        r = lnv_uireg_add_event_(ui, e->name, e->routing, e->id, NULL);
        if (r != LNV_OK) return r;
    }

    /* Built-in base classes registered at UI creation (RFC-0011 §6). */
    r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_node_, NULL, 0u, 0u);
    if (r == LNV_OK) r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_control_, NULL, 0u, 0u);
    if (r == LNV_OK) r = lnv_uireg_register_builtin_class_(ui, &lnv_meta_widget_root_, NULL, 0u, 0u);
    return r;
}

void lnv_uireg_destroy_(LnvUi *ui)
{
    size_t i;
    for (i = 0u; i < ui->classes.count; ++i) {
        LnvUiClassEntry_ *c = *LNV_VEC_AT(&ui->classes, LnvUiClassEntry_ *, i);
        lnv_uival_strfree_(ui->alloc, c->name);
        if (c->own_props != NULL) {
            lnv_free(ui->alloc, c->own_props, (size_t)c->own_prop_count * sizeof(LnvPropId), LNV_ALIGNOF(LnvPropId));
        }
        lnv_uireg_free_class_defaults_(ui, c);
        lnv_uireg_free_class_events_(ui, c);
        if (c->attached_props != NULL) {
            lnv_free(ui->alloc, c->attached_props, (size_t)c->attached_prop_count * sizeof(LnvPropId), LNV_ALIGNOF(LnvPropId));
        }
        lnv_free(ui->alloc, c, sizeof(LnvUiClassEntry_), LNV_ALIGNOF(LnvUiClassEntry_));
    }
    lnv_vec_destroy(&ui->classes);

    for (i = 0u; i < ui->props.count; ++i) {
        LnvUiPropEntry_ *p = *LNV_VEC_AT(&ui->props, LnvUiPropEntry_ *, i);
        lnv_uireg_free_prop_entry_(ui, p);
        lnv_free(ui->alloc, p, sizeof(LnvUiPropEntry_), LNV_ALIGNOF(LnvUiPropEntry_));
    }
    lnv_vec_destroy(&ui->inheritable_props);
    lnv_vec_destroy(&ui->props);

    for (i = 0u; i < ui->events.count; ++i) {
        LnvUiEventEntry_ *e = LNV_VEC_AT(&ui->events, LnvUiEventEntry_, i);
        lnv_uival_strfree_(ui->alloc, e->name);
    }
    lnv_vec_destroy(&ui->events);
}

/* ==== Public Registry APIs =================================================================== */

/* Why the class cannot be registered. */
static LnvResult lnv_uireg_refuse_(LnvUi *ui, LnvResult r, const char *cls, const char *fmt, ...) LNV_PRINTF_FORMAT(4, 5);

static LnvResult lnv_uireg_refuse_(LnvUi *ui, LnvResult r, const char *cls, const char *fmt, ...)
{
    char why[480]; /* lnv_ui_fail_ has room for 511 with the name of the class */
    va_list ap;
    va_start(ap, fmt);
    (void)vsnprintf(why, sizeof(why), fmt, ap);
    va_end(ap);
    return lnv_ui_fail_(ui, r, "lnv_ui_register_widget: '%s': %s", cls, why);
}

/* `what`: which value of `p` it is. */
static LnvResult lnv_uireg_refuse_value_(LnvUi *ui, LnvResult r, const char *cls, const char *what, const LnvUiPropEntry_ *p,
                                         const LnvValue *v)
{
    char where[96];
    (void)snprintf(where, sizeof(where), "lnv_ui_register_widget: '%s': %s", cls, what);
    return lnv_uival_refuse_(ui, r, where, p, v);
}

/* What nobody has filled in: 0 of its type, and no limits. */
static void lnv_uireg_fill_in_(LnvPropertyDesc *pd)
{
    if (pd->default_value.type == LNV_VALUE_NONE) {
        memset(&pd->default_value, 0, sizeof(pd->default_value));
        pd->default_value.type = pd->type;
        if (pd->type == LNV_VALUE_TRANSFORM) pd->default_value.u.transform = lnv_mat3_identity();
    }
    if (pd->min_value == 0.0f && pd->max_value == 0.0f) {
        pd->min_value = -INFINITY;
        pd->max_value = INFINITY;
    }
}

/* Can a layout name it? */
static void lnv_uireg_check_name_(LnvUi *ui, const char *cls, const char *name)
{
    const char *c = name;
    char last = '.'; /* names can have parts, and each of them begins with a letter */
    for (; *c != '\0'; ++c) {
        const bool letter = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || *c == '_';
        if (!letter && (last == '.' || (*c != '.' && !(*c >= '0' && *c <= '9')))) break;
        last = *c;
    }
    if (*c != '\0' || last == '.') {
        lnv_log_write(lnv_context_log_sink(ui->ctx), LNV_LOG_WARN, "ui", NULL, 0,
                      "lnv_ui_register_widget: '%s': no layout can use the name '%s', which is not letters, digits and '_'", cls,
                      name);
    }
}

/* In the order of LnvWidgetCallbacks. */
static const char lnv_uireg_cb_names_[] =
    "init\0fini\0measure\0arrange\0draw\0event\0semantics\0property_changed\0hit_test\0semantic_virtual_children\0"
    "semantic_info\0semantic_action\0semantic_focused_sub_id\0semantic_hit_test_sub_id\0semantic_text_unit_range\0"
    "semantic_text_rects\0semantic_text_hit_test\0drag_items\0drop_place\0touch_drag\0semantic_row\0semantic_row_action\0"
    "semantic_focused_row";

/* LNV_UI_CB_(...) of all that `cb` has. */
static uint32_t lnv_uireg_cb_mask_(const LnvWidgetCallbacks *cb)
{
    uint32_t mask = 0u, bit = 1u;
    size_t at = offsetof(LnvWidgetCallbacks, init);
    size_t end = cb == NULL ? 0u : cb->size < sizeof(*cb) ? cb->size : sizeof(*cb);
    for (; at + sizeof(void (*)(void)) <= end; at += sizeof(void (*)(void)), bit <<= 1u) {
        void (*fn)(void);
        memcpy(&fn, (const char *)cb + at, sizeof(fn));
        if (fn != NULL) mask |= bit;
    }
    return mask;
}

/* The built-in classes with a state that others can extend. What they know a node of theirs by is lnv_ui_kind_, and each has a test
 * (ui.custom.*). */
static bool lnv_uireg_is_open_(LnvWidgetClassId id)
{
    switch (id) {
    case LNV_WIDGET_BUTTON:
    case LNV_WIDGET_LIST_VIEW:
    case LNV_WIDGET_SCROLL_AREA:
    case LNV_WIDGET_SCROLL_VIEW:
    case LNV_WIDGET_SLIDER:
    case LNV_WIDGET_TAB_VIEW:
    case LNV_WIDGET_TABLE_VIEW:
    case LNV_WIDGET_TEXT:
    case LNV_WIDGET_EFFECT_TEXT:
    case LNV_WIDGET_ANIMATED_IMAGE:
    case LNV_WIDGET_PARTICLE_VIEW:
    case LNV_WIDGET_TILT_VIEW:
    case LNV_WIDGET_MIRROR_VIEW:
    case LNV_WIDGET_GLASS_VIEW:
    case LNV_WIDGET_TREE_VIEW:
    case LNV_WIDGET_VIEWPORT3D:
        return true;
    default:
        return id >= LNV_UI_CUSTOM_ID_FIRST;
    }
}

/* Does the class go on where `base` ends (RFC-0043 §5.3)? Fills in all that depends on it.
 *
 * A class that does not, and whose base has a state, must have every callback of the base itself, or those of the base would take
 * its state for their own. So a callback that a built-in widget gets one day, and did not have before, would make a class that is
 * complete now fail. Then: give it only to classes with `extends`, and leave it out here. */
static LnvResult lnv_uireg_extend_(LnvUi *ui, const LnvWidgetClassDesc *desc, const LnvUiClassEntry_ *base, LnvUiClassEntry_ *cls)
{
    const size_t align = desc->state_align != 0u ? desc->state_align : 16u;
    const bool wanted = LNV_DESC_HAS(desc, LnvWidgetClassDesc, flags) &&
                        (desc->flags & LNV_WIDGET_CLASS_EXTENDS_BASE) != 0u;
    cls->own_cb = lnv_uireg_cb_mask_(desc->callbacks);
    if (base->levels >= LNV_UI_MAX_CLASS_LEVELS) {
        return lnv_uireg_refuse_(ui, LNV_ERR_LIMIT_EXCEEDED, desc->name, "more than %u classes in the inheritance chain",
                                 (unsigned)LNV_UI_MAX_CLASS_LEVELS);
    }
    cls->levels = (uint8_t)(base->levels + 1u);
    cls->state_size = cls->own_state_size = desc->state_size;
    cls->state_align = align;
    /* A class that only adds properties and defaults cannot mean anything else, and a ScrollArea is of no use without its state. */
    cls->extends = wanted || base->kind == LNV_WIDGET_SCROLL_AREA || (cls->own_cb == 0u && desc->state_size == 0u && lnv_uireg_is_open_(base->id));
    if (cls->extends) {
        if (base->state_size > 0u && !lnv_uireg_is_open_(base->id)) {
            return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, desc->name,
                                     "cannot extend '%s'. Of the built-in classes with a state only AnimatedImage, Button, EffectText, "
                                     "GlassView, ListView, MirrorView, ParticleView, ScrollArea, ScrollView, Slider, TabView, TableView, Text, TiltView, TreeView and Viewport3D can be extended. Put a %s inside "
                                     "of the widget instead", base->name, base->name);
        }
        if (base->state_size > 0u) cls->kind = base->kind;
        cls->hooks = base->hooks;
        cls->fonts_changed = base->fonts_changed;
        cls->touch_part = base->touch_part;
        cls->pinches = base->pinches;
        cls->project = base->project;
        cls->ground = base->ground;
        cls->child_sem = base->child_sem;
        cls->uses_builtin_strs = base->uses_builtin_strs;
        cls->uses_date_style = base->uses_date_style;
        if (desc->state_size == 0u) {
            cls->state_size = base->state_size;
            cls->state_align = base->state_align;
        } else {
            size_t at = 0u;
            if (lnv_add_overflow_size(base->state_size, align - 1u, &at) ||
                lnv_add_overflow_size(at & ~(align - 1u), desc->state_size, &cls->state_size)) {
                return lnv_uireg_refuse_(ui, LNV_ERR_LIMIT_EXCEEDED, desc->name, "state_size is too large");
            }
            cls->own_state_at = at & ~(align - 1u);
            if (cls->state_align < base->state_align) cls->state_align = base->state_align;
        }
        return LNV_OK;
    }
    if (base->state_size > 0u) {
        const uint32_t missing = lnv_uireg_cb_mask_(&base->resolved_cb) & ~cls->own_cb;
        if (missing != 0u) {
            const char *name = lnv_uireg_cb_names_;
            char list[320];
            size_t len = 0u;
            uint32_t bit;
            for (bit = 1u; bit != 0u && bit <= missing; bit <<= 1u, name += strlen(name) + 1u) {
                const size_t n = strlen(name);
                if ((missing & bit) == 0u || len + n + 3u > sizeof(list)) continue;
                if (len > 0u) {
                    list[len++] = ',';
                    list[len++] = ' ';
                }
                memcpy(list + len, name, n);
                len += n;
            }
            list[len] = '\0';
            if (!lnv_uireg_is_open_(base->id)) {
                return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, desc->name,
                                         "its base '%s' has a state of its own and cannot be extended. Put a %s inside of the widget "
                                         "instead, or fill in the callbacks that would get the wrong state: %s", base->name, base->name,
                                         list);
            }
            return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, desc->name,
                                     "its base '%s' has a state of its own. Set LNV_WIDGET_CLASS_EXTENDS_BASE in `flags`, or fill in "
                                     "the callbacks that would get the wrong state: %s", base->name, list);
        }
    }
    return LNV_OK;
}

/* Rows are made for a screen reader by the code of ScrollArea, which others do not have. */
static LnvResult lnv_uireg_check_row_cb_(LnvUi *ui, const LnvWidgetClassDesc *desc, const LnvUiClassEntry_ *cls)
{
    if ((cls->own_cb & (LNV_UI_CB_(semantic_row) | LNV_UI_CB_(semantic_row_action) | LNV_UI_CB_(semantic_focused_row))) == 0u) return LNV_OK;
    if (cls->hooks != NULL && cls->hooks->area != NULL) return LNV_OK;
    return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, desc->name, "semantic_row* and semantic_focused_row need the base ScrollArea");
}

/* The property as it will be when its class is registered. `filled` is room for the description without gaps. */
static void lnv_uireg_describe_(const LnvPropertyDesc *pd, LnvPropertyDesc *filled, LnvUiPropEntry_ *out)
{
    *filled = *pd;
    lnv_uireg_fill_in_(filled);
    memset(out, 0, sizeof(*out));
    out->id = lnv_uireg_lookup_map_(lnv_uireg_builtin_props_, sizeof(lnv_uireg_builtin_props_) / sizeof(lnv_uireg_builtin_props_[0]),
                                    pd->name);
    out->name = (char *)(uintptr_t)pd->name;
    out->type = pd->type;
    out->value_name_count = pd->value_name_count;
    out->min_value = filled->min_value;
    out->max_value = filled->max_value;
}

/* The default rules of the class (RFC-0043 §7). Whether a token is there depends on the theme, which nobody knows yet. */
static LnvResult lnv_uireg_check_rules_(LnvUi *ui, const LnvWidgetClassDesc *desc, const LnvUiClassEntry_ *base, LnvUiClassEntry_ *cls)
{
    const char *name = desc->name;
    uint32_t i, k;
    LnvResult r;
    if (desc->default_rule_count == 0u) return LNV_OK;
    if (desc->default_rules == NULL) {
        return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "default_rules is NULL, but its count is not 0");
    }
    if (desc->default_rule_count > LNV_THEME_MAX_RULES) {
        return lnv_uireg_refuse_(ui, LNV_ERR_LIMIT_EXCEEDED, name, "%u default_rules, more than %u", (unsigned)desc->default_rule_count,
                                 (unsigned)LNV_THEME_MAX_RULES);
    }
    for (i = 0u; i < desc->default_rule_count; ++i) {
        const LnvStyleRule *rule = &desc->default_rules[i];
        if (rule->widget != NULL && rule->widget[0] != '\0' && strcmp(rule->widget, name) != 0) {
            return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "default_rules[%u] is for '%s'; leave `widget` NULL: a class says "
                                     "only how itself looks", (unsigned)i, rule->widget);
        }
        if (rule->setter_count > 0u && rule->setters == NULL) {
            return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "setters of default_rules[%u] is NULL, but its count is not 0",
                                     (unsigned)i);
        }
        for (k = 0u; k < rule->setter_count; ++k) {
            const LnvStyleSetter *s = &rule->setters[k];
            const bool token = s->token != NULL && s->token[0] != '\0';
            const LnvUiPropEntry_ *p;
            LnvUiPropEntry_ made;
            LnvPropertyDesc filled;
            LnvValue v = s->value;
            uint32_t j = 0u;
            if (s->property == NULL || s->property[0] == '\0') {
                return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "setters[%u] of default_rules[%u] has no property",
                                         (unsigned)k, (unsigned)i);
            }
            while (j < desc->property_count && strcmp(desc->properties[j].name, s->property) != 0) ++j;
            p = lnv_uireg_prop_by_name_(ui, s->property);
            if (p == NULL && j < desc->property_count) {
                lnv_uireg_describe_(&desc->properties[j], &filled, &made);
                p = &made;
            } else if (p != NULL && j == desc->property_count && (p->flags & LNV_PROP_INHERITS) == 0u &&
                       !lnv_uireg_class_has_prop_(ui, base->slot, p->id)) {
                p = NULL;
            }
            if (p == NULL) {
                return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "default_rules[%u] sets '%s', which is no property of this "
                                         "class", (unsigned)i, s->property);
            }
            if (!token && v.type == LNV_VALUE_NONE) {
                return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "default_rules[%u] has neither a token nor a value for '%s'",
                                         (unsigned)i, s->property);
            }
            if (v.type != LNV_VALUE_NONE && !(v.type == LNV_VALUE_COLOR && p->type == LNV_VALUE_BRUSH)) {
                r = lnv_uival_validate_(ui, p, &v);
                if (r != LNV_OK) return lnv_uireg_refuse_value_(ui, r, name, "value in default_rules", p, &v);
            }
            if (s->transition_ns < 0 || (s->transition_ns > 0 && lnv_ease_validate(&s->transition_easing) != LNV_OK)) {
                return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "transition of '%s' in default_rules[%u] is not valid",
                                         s->property, (unsigned)i);
            }
        }
    }
    r = lnv_theme_create_rules_(ui->ctx, desc->default_rules, desc->default_rule_count, &cls->default_rules);
    if (r == LNV_OK || r == LNV_ERR_OUT_OF_MEMORY) return r;
    return lnv_uireg_refuse_(ui, r, name, "default_rules: %s", lnv_context_last_error(ui->ctx)); /* a style_class that is none */
}

/* Says what is wrong with the description of an application, and fills in what lnv_uireg_add_class_ wants in `cls`. After an error
 * nothing of `cls` is to be freed. */
static LnvResult lnv_uireg_check_(LnvUi *ui, const LnvWidgetClassDesc *desc, LnvUiClassEntry_ *cls)
{
    const LnvUiClassEntry_ *base;
    const char *name;
    uint32_t i;
    LnvResult r;

    if (desc->size < offsetof(LnvWidgetClassDesc, flags)) {
        return lnv_ui_fail_(ui, LNV_ERR_INVALID_ARGUMENT,
                            "lnv_ui_register_widget: LnvWidgetClassDesc.size is %u; use lnv_widget_class_desc_default()",
                            (unsigned)desc->size);
    }
    name = desc->name;
    if (name == NULL || name[0] == '\0') {
        return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, "", "a class needs a name");
    }
    if (desc->content > LNV_CONTENT_MULTIPLE) {
        return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "content is %u, which is no LNV_CONTENT_*",
                                 (unsigned)desc->content);
    }
    if (desc->property_count > LNV_UI_MAX_CLASS_PROPERTIES) {
        return lnv_uireg_refuse_(ui, LNV_ERR_LIMIT_EXCEEDED, name, "%u properties, more than %u", (unsigned)desc->property_count,
                                 (unsigned)LNV_UI_MAX_CLASS_PROPERTIES);
    }
    if ((desc->property_count > 0u && desc->properties == NULL) || (desc->event_count > 0u && desc->events == NULL)) {
        return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "%s is NULL, but its count is not 0",
                                 desc->property_count > 0u && desc->properties == NULL ? "properties" : "events");
    }
    if ((desc->state_align & (desc->state_align - 1u)) != 0u) { /* 0 is fine */
        return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "state_align must be a power of two");
    }
    if (desc->callbacks != NULL &&
        desc->callbacks->size < offsetof(LnvWidgetCallbacks, semantic_virtual_children)) {
        return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name,
                                 "LnvWidgetCallbacks.size is %u; use lnv_widget_callbacks_init()", (unsigned)desc->callbacks->size);
    }
    if (LNV_DESC_HAS(desc, LnvWidgetClassDesc, flags) && (desc->flags & ~LNV_WIDGET_CLASS_EXTENDS_BASE) != 0u) {
        return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "unknown bits in flags, which is 0x%x", (unsigned)desc->flags);
    }
    if (lnv_uireg_class_by_name_(ui, name) != NULL) {
        return lnv_uireg_refuse_(ui, LNV_ERR_ALREADY_EXISTS, name, "a class of this name is registered already");
    }
    if (ui->custom_widget_count >= LNV_UI_MAX_CUSTOM_WIDGETS) {
        return lnv_uireg_refuse_(ui, LNV_ERR_LIMIT_EXCEEDED, name, "more than %u classes", (unsigned)LNV_UI_MAX_CUSTOM_WIDGETS);
    }

    base = lnv_uireg_class_by_name_(ui, desc->base != NULL ? desc->base : "Control");
    if (base == NULL && lnv_uireg_lookup_map_(lnv_uireg_builtin_widgets_,
                                              sizeof(lnv_uireg_builtin_widgets_) / sizeof(lnv_uireg_builtin_widgets_[0]),
                                              desc->base) != 0u) {
        char fn[64];
        size_t at = 0u;
        for (i = 0u; desc->base[i] != '\0' && at + 2u < sizeof(fn); ++i) { /* ScrollArea -> scroll_area */
            const char c = desc->base[i];
            const bool big = c >= 'A' && c <= 'Z';
            if (big && i > 0u) fn[at++] = '_';
            fn[at++] = big ? (char)(c - 'A' + 'a') : c;
        }
        fn[at] = '\0';
        return lnv_uireg_refuse_(ui, LNV_ERR_NOT_FOUND, name, "base class '%s' is not registered; call lnv_ui_register_widget_%s first",
                                 desc->base, fn);
    }
    if (base == NULL) {
        return lnv_uireg_refuse_(ui, LNV_ERR_NOT_FOUND, name, "base class '%s' is not registered", desc->base);
    }

    for (i = 0u; i < desc->property_count; ++i) {
        const LnvPropertyDesc *pd = &desc->properties[i];
        LnvPropertyDesc filled;
        const LnvUiPropEntry_ *prev;
        LnvUiPropEntry_ made;
        uint32_t j;
        if (pd->name == NULL || pd->name[0] == '\0') {
            return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "properties[%u] has no name", (unsigned)i);
        }
        if (pd->type == LNV_VALUE_NONE || pd->type > LNV_VALUE_FILTERS) {
            return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "type of property '%s' is %u, which is no LNV_VALUE_*",
                                     pd->name, (unsigned)pd->type);
        }
        for (j = 0u; j < i; ++j) {
            if (strcmp(desc->properties[j].name, pd->name) == 0) {
                return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "property '%s' is there twice", pd->name);
            }
        }
        if (pd->value_name_count > 1024u || (pd->type == LNV_VALUE_FLAGS && pd->value_name_count > 32u)) {
            return lnv_uireg_refuse_(ui, pd->value_name_count > 1024u ? LNV_ERR_LIMIT_EXCEEDED : LNV_ERR_INVALID_ARGUMENT, name,
                                     "property '%s' has %u value_names, more than %u", pd->name, (unsigned)pd->value_name_count,
                                     pd->type == LNV_VALUE_FLAGS ? 32u : 1024u);
        }
        if ((pd->type == LNV_VALUE_ENUM || pd->type == LNV_VALUE_FLAGS || pd->value_name_count > 0u) &&
            (pd->value_name_count == 0u || pd->value_names == NULL)) {
            return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "property '%s' needs value_names", pd->name);
        }
        for (j = 0u; j < pd->value_name_count; ++j) {
            if (pd->value_names[j] == NULL) {
                return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "value_names[%u] of property '%s' is NULL", (unsigned)j,
                                         pd->name);
            }
        }
        prev = lnv_uireg_prop_by_name_(ui, pd->name);
        if (prev != NULL && !lnv_uireg_prop_matches_(prev, pd)) {
            return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name,
                                     "property '%s' conflicts with the one of that name that there is already: another type, other "
                                     "value_names, or only one of them is attached", pd->name);
        }
        if (prev == NULL) {
            lnv_uireg_check_name_(ui, name, pd->name);
            lnv_uireg_describe_(pd, &filled, &made);
            pd = &filled;
            prev = &made;
        }
        if (pd->default_value.type != LNV_VALUE_NONE) {
            r = lnv_uival_validate_(ui, prev, &pd->default_value);
            if (r != LNV_OK) return lnv_uireg_refuse_value_(ui, r, name, "default", prev, &pd->default_value);
        }
    }

    for (i = 0u; i < desc->event_count; ++i) {
        const LnvEventDesc *ed = &desc->events[i];
        const LnvUiEventEntry_ *prev;
        if (ed->name == NULL || ed->name[0] == '\0') {
            return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "events[%u] has no name", (unsigned)i);
        }
        prev = lnv_uireg_event_by_name_(ui, ed->name);
        if (ed->routing > LNV_ROUTING_TUNNEL_BUBBLE || (prev != NULL && prev->routing != ed->routing)) {
            return lnv_uireg_refuse_(ui, LNV_ERR_INVALID_ARGUMENT, name, "routing of event '%s' is %u, which is no LNV_ROUTING_*, or "
                                     "not that of the event of that name that there is already", ed->name, (unsigned)ed->routing);
        }
        if (prev == NULL) lnv_uireg_check_name_(ui, name, ed->name);
    }
    r = lnv_uireg_extend_(ui, desc, base, cls);
    if (r == LNV_OK) r = lnv_uireg_check_row_cb_(ui, desc, cls);
    if (r == LNV_OK && LNV_DESC_HAS(desc, LnvWidgetClassDesc, default_rule_count)) r = lnv_uireg_check_rules_(ui, desc, base, cls);
    if (r != LNV_OK) return r;
    cls->user = LNV_DESC_HAS(desc, LnvWidgetClassDesc, user) ? desc->user : NULL;
    lnv_uireg_check_name_(ui, name, name);
    return LNV_OK;
}

LnvResult lnv_ui_register_widget(LnvUi *ui, const LnvWidgetClassDesc *desc, LnvWidgetClassId *out_widget)
{
    LnvUiClassEntry_ cls;
    LnvUiRegMark_ mark;
    LnvMetaClassDesc_ d;
    uint32_t i;
    LnvResult r;
    if (out_widget != NULL) *out_widget = 0u;
    LNV_VERIFY_ARG(ui != NULL && desc != NULL);
    r = lnv_ui_enter_(ui, "lnv_ui_register_widget");
    if (r != LNV_OK) return r;
    memset(&cls, 0, sizeof(cls));
    r = lnv_uireg_check_(ui, desc, &cls);
    if (r != LNV_OK) return r;

    lnv_uireg_mark_(ui, &mark);
    cls.id = ui->next_custom_widget_id++;
    if (desc->event_count > 0u) {
        size_t bytes = 0u;
        if (!lnv_mul_overflow_size((size_t)desc->event_count, sizeof(LnvUiEventType), &bytes)) {
            cls.own_events = (LnvUiEventType *)lnv_alloc(ui->alloc, bytes, LNV_ALIGNOF(LnvUiEventType));
        }
        r = cls.own_events != NULL ? LNV_OK : LNV_ERR_OUT_OF_MEMORY;
        if (r == LNV_OK) cls.own_event_count = desc->event_count;
        for (i = 0u; r == LNV_OK && i < desc->event_count; ++i) {
            r = lnv_uireg_add_event_(ui, desc->events[i].name, desc->events[i].routing, 0u, &cls.own_events[i]);
            if (r == LNV_ERR_ALREADY_EXISTS) r = LNV_OK;
        }
        if (r != LNV_OK) {
            lnv_uireg_rollback_(ui, &cls, 0u, 0u, &mark);
            return r;
        }
    }
    memcpy(&d, desc, sizeof(d));
    if (d.base == NULL) d.base = "Control";
    r = lnv_uireg_add_class_(ui, &d, desc->callbacks, &cls, &mark, lnv_uireg_fill_in_);
    if (r != LNV_OK) return r;
    lnv_ui_prepare_use_(ui);
    ui->custom_widget_count++;
    if (cls.default_rules != NULL) ui->default_rules += desc->default_rule_count;
    if (out_widget != NULL) *out_widget = cls.id;
    return LNV_OK;
}

LnvResult lnv_ui_find_widget(const LnvUi *ui, const char *name, LnvWidgetClassId *out_widget)
{
    const LnvUiClassEntry_ *c;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && name != NULL && out_widget != NULL);
    *out_widget = 0u;
    r = lnv_ui_enter_(ui, "lnv_ui_find_widget");
    if (r != LNV_OK) return r;
    c = lnv_uireg_class_by_name_(ui, name);
    if (c == NULL) return LNV_ERR_NOT_FOUND;
    *out_widget = c->id;
    return LNV_OK;
}

LnvResult lnv_ui_find_event(const LnvUi *ui, const char *name, LnvUiEventType *out_type)
{
    const LnvUiEventEntry_ *e;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && name != NULL && out_type != NULL);
    *out_type = 0u;
    r = lnv_ui_enter_(ui, "lnv_ui_find_event");
    if (r != LNV_OK) return r;
    e = lnv_uireg_event_by_name_(ui, name);
    if (e == NULL) return LNV_ERR_NOT_FOUND;
    *out_type = e->id;
    return LNV_OK;
}

LnvResult lnv_ui_register_event(LnvUi *ui, const char *name, uint32_t routing, LnvUiEventType *out_type)
{
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && name != NULL && out_type != NULL);
    *out_type = 0u;
    r = lnv_ui_enter_(ui, "lnv_ui_register_event");
    if (r != LNV_OK) return r;
    return lnv_uireg_add_event_(ui, name, routing, 0u, out_type);
}

LnvResult lnv_ui_find_property(const LnvUi *ui, const char *name, LnvPropId *out_prop)
{
    const LnvUiPropEntry_ *p;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && name != NULL && out_prop != NULL);
    *out_prop = 0u;
    r = lnv_ui_enter_(ui, "lnv_ui_find_property");
    if (r != LNV_OK) return r;
    p = lnv_uireg_prop_by_name_(ui, name);
    if (p == NULL) return LNV_ERR_NOT_FOUND;
    *out_prop = p->id;
    return LNV_OK;
}

LnvResult lnv_ui_property_info(const LnvUi *ui, LnvPropId prop, LnvPropertyInfo *out_info)
{
    const LnvUiPropEntry_ *p;
    LnvResult r;
    LNV_VERIFY_ARG(ui != NULL && out_info != NULL);
    memset(out_info, 0, sizeof(*out_info));
    r = lnv_ui_enter_(ui, "lnv_ui_property_info");
    if (r != LNV_OK) return r;
    p = lnv_uireg_prop_by_id_(ui, prop);
    if (p == NULL) return LNV_ERR_NOT_FOUND;
    out_info->name = p->name;
    out_info->type = p->type;
    out_info->flags = p->flags;
    out_info->owner = p->owner;
    lnv_uival_materialize_(ui, &p->default_val, &out_info->default_value);
    out_info->value_names = p->value_names_const;
    out_info->value_name_count = p->value_name_count;
    out_info->min_value = p->min_value;
    out_info->max_value = p->max_value;
    return LNV_OK;
}

bool lnv_ui_widget_has_property(const LnvUi *ui, LnvWidgetClassId widget, LnvPropId prop)
{
    const LnvUiClassEntry_ *c;
    if (ui == NULL || lnv_context_check_thread(ui->ctx) != LNV_OK) return false;
    c = lnv_uireg_class_by_id_(ui, widget);
    if (c == NULL) return false;
    return lnv_uireg_class_has_prop_(ui, c->slot, prop);
}
