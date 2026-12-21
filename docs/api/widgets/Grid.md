# `Grid`

Two-dimensional track-based layout container supporting auto, star weights, spans, and shared track groups.

- **ID**: `LNV_WIDGET_GRID` (`9`)
- **Base**: `Control` · **Registration group**: `LNV_WIDGETS_LAYOUT`
- **Category**: `layout` · **Content**: `multiple` · **Focusable**: `false` · **Stability**: `stable` (since `0.1`)

## Properties

| Name | Macro | Type | Default | Flags | Description |
|---|---|---|---|---|---|
| `columns` | `LNV_PROP_COLUMNS` | `Tracks` | `"1*"` | bindable | Column track specification. |
| `rows` | `LNV_PROP_ROWS` | `Tracks` | `"auto"` | bindable | Row track specification. |
| `columnGap` | `LNV_PROP_COLUMN_GAP` | `Float` | `0.0` | bindable, animatable | Horizontal spacing between columns (DIP). |
| `rowGap` | `LNV_PROP_ROW_GAP` | `Float` | `0.0` | bindable, animatable | Vertical spacing between rows (DIP). |
| `Grid.row` | `LNV_PROP_GRID_ROW` | `Int32` | `0` | attached, bindable | Attached child row index. |
| `Grid.column` | `LNV_PROP_GRID_COLUMN` | `Int32` | `0` | attached, bindable | Attached child column index. |
| `Grid.rowSpan` | `LNV_PROP_GRID_ROW_SPAN` | `Int32` | `1` | attached, bindable | Attached number of rows spanned by the child. |
| `Grid.columnSpan` | `LNV_PROP_GRID_COLUMN_SPAN` | `Int32` | `1` | attached, bindable | Attached number of columns spanned by the child. |
