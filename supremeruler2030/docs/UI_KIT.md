# Paradox UI kit (for page authors)

Everything lives in `src/ui/ui.h` (namespace `sc::ui::w`). Pages draw inside the shell's content
area, which already has a 24px margin on both sides and a reserved scrollbar column. Do not add your
own outer padding.

## Tokens (logical px, 4px grid; getters return screen px at the current scale)

| Getter | Value | Use |
|---|---|---|
| `w::ControlH()` | 32 | height of every single-line control (buttons, inputs, combos, sliders, search, toggles, segmented) |
| `w::Pad()` | 16 | card padding, all four sides (BeginCard does it) |
| `w::Gap()` | 16 | between cards / sections: `w::CardGap()` |
| `w::GapSm()` | 8 | between controls in a row (`w::SameRow()`), between stacked rows |
| `w::Radius()` / `w::RadiusSm()` | 6 / 4 | cards, controls, dialogs / badges, key caps |
| `w::LabelW()` | 168 | form label column |
| `w::Px(v)` | v * scale | any other size; only use `tok::kSpace1..kSpace8` (4, 8, 12, 16, 24, 32) |

Fonts (`theme::F()`): body (text, controls), bodyBold (card titles, primary buttons), small (hints,
captions, badges, table headers), heading (stat values, dialog titles), title (page title, shell only),
mono (numbers, addresses).

## Which helper for what

- **Card**: `BeginCard(id)` .. `EndCard()`; always full width (or inside `BeginColumns`). Separate cards with `CardGap()`.
- **Card title row**: `CardHeader(title, hint)`. With extras: `BeginCardHeader`, left items (Badge), `CardHeaderRight()`, right items joined by `SameRow()`, `EndCardHeader()`. The right group ends exactly on the card's inner edge. `SectionTitle` inside a card == `CardHeader`; outside a card it is a small section label.
- **Form**: `BeginForm(id, actionW)`, then per row `FormRow(label, help)` + one control (width is preset), optional `FormAction()` + button of `FormActionW()`; `FormText` for read-only rows; `EndForm()`. `KeyValue` rows inside a form use the same label column.
- **Equal columns** (stat tiles, side-by-side cards): `BeginColumns(id, n)`, `NextColumn()` before each cell, `EndColumns()`. `Stat` always reserves its sub line, so tiles in one row have equal heights (pass the same kind of content to each).
- **Buttons**: `PrimaryButton` (one per card, the main action), `SecondaryButton`, `Button(label, ButtonKind::Danger)` (no confirm), `DangerButton(label, text)` (confirm dialog). Row of buttons: `BeginButtonRow(n, equal, alignRight)`, `RowButton(...)`, `EndButtonRow()`. Width of a button you need to reserve: `ButtonW(label)`.
- **Choice**: `Segmented` for 2-7 options (game speed, modes) instead of radio buttons; `Combo` / `BeginCombo`+`ComboItem`+`EndCombo` for lists; `Toggle` for booleans (not `Checkbox`).
- **Numbers**: `InputNumber`, `InputInt`, `InputMoney` (right-aligned mono fields), `Slider` / `SliderInt` (track + separate value field, the value is never covered).
- **Tables** (cells share the body-font baseline, so mono numbers line up with text): `BeginTable(id, cols, extraFlags, height, dense)`, `TableColumn(label, width, Align)`, `TableHeaders()`, then per row `TableRow()` + `ImGui::TableNextColumn()` + `CellText` / `CellMono` / `CellInputNumber` / any control with `SetNextItemWidth(-FLT_MIN)`, `EndTable()`. Numeric columns: `Align::Right` + `CellMono`. Use `dense` for read-only lists; editable tables use normal rows (ControlH + 8).
- **Text**: `Muted(text)`, `Caption(text)` (small muted wrapped), `Badge(text, color)`, `Help(text)`, `StatusDot`.
- **Formatting**: `Number`, `Fixed`, `Signed` (+0.76, never -0.00), `Percent(0.43)` = "43%", `Money` = "$1.25B", `Hex`.
- **Dialogs**: `BeginDialog(id, title)`, `DialogText`, `DialogActions(confirm, kind)`, `EndDialog()`; open with `ImGui::OpenPopup(id)`.
- **Icons**: `DrawIcon(dl, Icon::..., center, color)` or `IconInline(icon, color)`. Chevrons, close, check, plus, minus, search, info, alert.
- **Layout**: `VSpace(px)` sets the exact gap to the next item; `AlignRight(width)`; `BeginRightGroup`/`EndRightGroup` right-aligns anything on the current line; `EqualW(n)`; `Divider()`.

## Snippets

```cpp
// Card with title row and right-aligned controls
w::BeginCard("##relations");
w::BeginCardHeader("Relations", "between the two countries");
w::Badge("Experimental", theme::Accent());
w::CardHeaderRight();
w::Toggle("Symmetric", &ps.symmetric);
w::SameRow();
w::Help("Writes both directions.");
w::EndCardHeader();
// ... content ...
w::EndCard();
w::CardGap();

// Form grid with an action column
w::BeginForm("##unit", w::ButtonW("Apply"));
w::FormRow("Strength", "0 = destroyed, 1 = full strength");
w::Slider("##str", &draft.strength, 0.0f, 1.0f);
if (w::FormAction() && w::PrimaryButton("Apply", ImVec2(w::FormActionW(), 0))) Apply();
w::FormRow("Design");
w::Combo("##design", &design, names, count);
w::EndForm();

// Table: numeric columns right-aligned, editable cell
if (w::BeginTable("##rel", 4)) {
    w::TableColumn("Relation", -1.2f);
    w::TableColumn("A to B", -0.8f, w::Align::Right);
    w::TableColumn("New value", -1.6f);
    w::TableColumn("##apply", w::ButtonW("Apply"));
    w::TableHeaders();
    for (int k = 0; k < 3; ++k) {
        ImGui::PushID(k);
        w::TableRow();
        ImGui::TableNextColumn(); w::CellText(kKinds[k].label);
        ImGui::TableNextColumn(); w::CellMono(w::Signed(ab[k]).c_str(), RelColor(k, ab[k]));
        ImGui::TableNextColumn(); ImGui::SetNextItemWidth(-FLT_MIN); w::Slider("##v", &draft[k], -1, 1, 2, true);
        ImGui::TableNextColumn(); if (w::PrimaryButton("Apply", ImVec2(-FLT_MIN, 0))) Apply(k);
        ImGui::PopID();
    }
    w::EndTable();
}

// Button rows
w::BeginButtonRow(2);                     // natural widths, left
w::RowButton("Make friends"); w::RowButton("Make enemies");
w::EndButtonRow();
w::BeginButtonRow(4, /*equal*/ true);     // fills the row, equal widths
// ...
w::BeginButtonRow(2, false, /*alignRight*/ true);
w::RowButton("Cancel"); w::RowButton("Save", w::ButtonKind::Primary);
w::EndButtonRow();

// Stat tiles
if (w::BeginColumns("##stats", 4)) {
    w::NextColumn(); w::Stat("Treasury", w::Money(t).c_str());
    w::NextColumn(); w::Stat("Approval", w::Percent(a).c_str(), "uneasy", theme::Warn());
    // ...
    w::EndColumns();
}
```

## Rules

1. Use kit buttons for every action (`PrimaryButton`/`SecondaryButton`/`Button`), never raw `ImGui::Button` / `SmallButton`.
2. No hard-coded pixel offsets: sizes come from the getters or `w::Px(tok::...)`. No `S(12)`-style magic numbers.
3. Never `SameLine(x)` with magic widths; use `SameRow()`, `AlignRight`, `BeginRightGroup`, forms, columns or tables.
4. Space between cards is `CardGap()`; never `Dummy(0, S(8))`. Vertical gaps inside a card: `VSpace(w::GapSm())` or `VSpace(w::Gap())`.
5. Every control on a row has `ControlH()`; put text next to controls with `ImGui::AlignTextToFramePadding()` or use a form.
6. Numbers: right-aligned, mono, formatted with the kit (no `"%+.2f"`, never "-0.00").
7. No unicode symbols at all: no arrows, check marks, crosses, triangles, bullets, stars, dashes, middle dots, times signs, ellipsis literals, emoji. Write words ("to", "x", "-") or draw `w::DrawIcon`. Empty values: "-" or "n/a".
8. No raw `ImGui::Combo`/`BeginCombo` (large triangle), `SliderFloat`/`SliderInt` (grab covers the value), `InputInt`/`InputDouble` (+/- buttons), `Checkbox`/`RadioButton` (32px boxes), `TableHeadersRow` (triangle sort arrow), `ProgressBar` (text over the fill). Use the kit versions above.
9. Never re-implement card titles (`TitleRow`-style helpers); use `CardHeader` / `BeginCardHeader`.
