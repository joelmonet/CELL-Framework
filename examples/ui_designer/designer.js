"use strict";

const model = CellDesignerModel;
const runtime = CellDesignerRuntime;
const {wideGrid, phoneGrid, kinds, skins} = model;
const query = selector => document.querySelector(selector);
const canvas = query("#canvas");
const canvasFrame = query("#canvas-frame");
const snapPlacement = query("#snap-placement");
const backgroundImage = document.createElement("img");
backgroundImage.className = "panel-background";
backgroundImage.alt = "";
canvas.append(backgroundImage);
const form = query("#properties");
const field = name => form.elements.namedItem(name);
const themeForm = query("#theme");
const status = query("#status");
const undoButton = query("#undo");
const redoButton = query("#redo");
const copyButton = query("#copy-controls");
const pasteButton = query("#paste-controls");
const componentSave = query("#component-save");
const componentList = query("#component-list");
const componentBindings = query("#component-bindings");
const components = new Map();
const componentStorage = "cell.ui-designer.components.v1";
const liveButton = query("#live-host");
const liveStatus = query("#live-host-status");
let liveDirectory, liveTimer, liveWriting = false, liveRevision = 0, lastLivePage;

const multiSelect = query("#multi-select");
const editArt = query("#edit-art");
const artworkElement = query("#artwork-element");
const backgroundFit = query("#background-fit");
const clearBackground = query("#clear-background");
const panelArtwork = artworkPicker(query("#panel-artwork-options"),
    asset => applyArtwork(() => setBackgroundArtwork(asset.artwork, asset.name + " applied.")));
const controlArtwork = artworkPicker(query("#control-artwork-options"), (asset, group) => {
    if (selected && artworkGroup(selected.kind) === group)
        applyArtwork(() => setControlArtwork(selected, asset.artwork, model.hasCapArtwork(selected.kind) ? asset.mode ?? "cap" : undefined,
            asset.name + " applied."));
});

const selectionTools = query("#selection-tools");
const layerElement = query("#layer-element");
const layerButtons = [...document.querySelectorAll("[data-layer-move]")];
const previewPanel = query("#preview-panel");
const previewFrame = previewPanel.querySelector("iframe");
const previewButton = query("#preview");
const controls = [];
const phoneBoxes = new Map();
const undoStack = [], redoStack = [];
const previewValues = new Map();
let previewProgram;
const encoder = new TextEncoder();
const historyLimit = 64;
let theme = {...model.defaultTheme};
let presentation = model.readPresentation();
let catalog = null;
let programs = null;
let selected;
let selection = [];
let localClipboard = "";
let preferLocalClipboard = false;
let grid = wideGrid;
let visibleRows = wideGrid.rows;
let generation = 0;
let layoutVersion = 0;
let saved = model.serialize([], theme, catalog, programs);

const meterStarters = {
    "output-vu": {label: "VU meter", width: 5, skin: "broadcast"},
    "gain-reduction": {label: "Gain reduction meter", width: 5, skin: "modern"}
};
const paletteItems = Object.entries(kinds).flatMap(([kind, {title}]) => kind === "meter"
    ? [[kind, title], ...Object.entries(meterStarters).map(([key, {label}]) => [key, label])]
    : [[kind, title]]);
for (const [kind, title] of paletteItems) {
    const button = document.createElement("button");
    button.type = "button";
    button.dataset.kind = kind;
    button.draggable = true;
    button.textContent = title;
    button.setAttribute("aria-label", "Add " + title.toLowerCase());
    button.onclick = () => addControl(kind);
    button.ondragstart = event => event.dataTransfer.setData("text/plain", kind);
    query("#palette").append(button);
}
for (const [value, label] of Object.entries(skins)) field("skin").add(new Option(label, value));
for (const [key, family] of Object.entries(model.typographyFamilies)) field("type-family").add(new Option(family.label, key));
const typeStyles = document.createElement("style");
typeStyles.textContent = runtime.fontCss(Object.keys(model.typographyFamilies).map(family => ({family}))) +
    "\n" + runtime.typographyCss;
document.head.append(typeStyles);

const typeFields = {family: "type-family", size: "type-size", weight: "type-weight", tracking: "type-tracking",
    alignment: "type-alignment", letterCase: "type-letter-case"};
function showTypography(typography = {}) {
    for (const [key, name] of Object.entries(typeFields)) field(name).value = typography[key] ?? "";
}
function inspectTypography() {
    const settings = {};
    for (const [key, name] of Object.entries(typeFields)) {
        const input = field(name);
        if (input.value !== "") settings[key] = input.type === "number" ? input.valueAsNumber : input.value;
    }
    return model.typographySettings(settings);
}

query("#silkscreen").onclick = () => showTypography(model.silkscreen);
query("#reset-typography").onclick = () => showTypography();
query("#display-glyphs").textContent = Object.keys(model.ledGlyphs).filter(character => character !== " ").join(" ");

function controlsOnly() {
    return controls.map(({tile, ...control}) => control);
}

function documentText() {
    return model.serialize(controlsOnly(), theme, catalog, programs, presentation);
}

function paintImage(image, artwork, fit) {
    if (artwork && image.getAttribute("src") !== artwork) image.src = artwork;
    if (!artwork) image.removeAttribute("src");
    image.hidden = !artwork;
    image.style.objectFit = fit;
}

function artworkGroup(kind) {
    if (model.hasCapArtwork(kind)) return kind;
    if (model.hasDisplayArtwork(kind)) return "display";
    if (model.hasSwitchArtwork(kind)) return "switch";
    if (kind === "indicator") return "indicator";
    return kind === "image" ? "panel" : "";
}

function artworkPicker(element, choose) {
    let previous;
    return (group, current) => {
        const assets = CellDesignerArtwork[group] ?? [];
        if (group !== previous) {
            previous = group;
            element.dataset.group = group;
            element.replaceChildren(...assets.map(asset => {
                const button = document.createElement("button");
                button.type = "button";
                const image = document.createElement("img");
                image.src = asset.artwork;
                image.alt = "";
                const label = document.createElement("span");
                label.textContent = asset.name;
                button.append(image, label);
                button.onclick = () => choose(asset, group);
                return button;
            }));
        }
        for (const [index, button] of Array.from(element.children).entries())
            button.setAttribute("aria-pressed", String(assets[index].artwork === current));
    };
}

function refreshControlArtwork(control) {
    const group = artworkGroup(control.kind);
    query("#control-artwork-library").hidden = !group;
    controlArtwork(group, control.artwork);
    query("#clear-artwork").disabled = !control.artwork;
    query("#artwork-placement-option").hidden = !control.artwork || !model.hasCapArtwork(control.kind);
    const mode = query("#artwork-placement");
    mode.querySelector('[value="pointer-cap"]').hidden = control.kind !== "knob";
    mode.value = control.artworkMode ?? "";
}

function applyArtwork(action) {
    try { action(); }
    catch (error) { status.textContent = error.message; }
}

function refreshProject(presentationOnly = false) {
    undoButton.disabled = !undoStack.length;
    redoButton.disabled = !redoStack.length;
    query("#project-state").textContent = documentText() === saved ? "" : "Unsaved changes";
    refreshCanvas();
    for (const name of Object.keys(model.defaultTheme)) {
        const value = model.displayTheme(theme, presentation)[name];
        themeForm.elements.namedItem(name).value = value;
        canvas.style.setProperty("--" + name, value);
    }
    backgroundFit.value = theme.backgroundFit ?? "cover";
    clearBackground.disabled = !theme.backgroundArtwork;
    paintImage(backgroundImage, theme.backgroundArtwork, backgroundFit.value);
    panelArtwork("panel", theme.backgroundArtwork);
    query("#parameter-keys").replaceChildren(...(catalog ?? []).map(({key, name}) => new Option(name, key)));
    refreshDisplayChoices();
    query("#catalog-status").textContent = catalog ? `${catalog.length} parameters loaded` : "No parameter snapshot loaded";
    query("#program-status").textContent = programs
        ? `${programs.banks.length} banks, ${programs.banks.reduce((count, bank) => count + bank.programs.length, 0)} programs`
        : "";
    query("#clear-parameters").disabled = !catalog;
    refreshAppearance(presentationOnly);
    refreshAppearanceBrowser();
    if (!previewPanel.hidden && !presentationOnly) renderPreview();
    queueLivePage();
}

function snapshot() {
    return {layout: controlsOnly(), theme, presentation, catalog, programs, selection: selection.map(control => controls.indexOf(control))};
}

function record(before, presentationOnly = false) {
    if (model.serialize(before.layout, before.theme, before.catalog, before.programs, before.presentation) === documentText()) return;
    undoStack.push(before);
    if (undoStack.length > historyLimit) undoStack.shift();
    redoStack.length = 0;
    refreshProject(presentationOnly);
}

function refreshBindingSource(control) {
    const meter = model.isMeterBinding(control);
    query("#binding-label").textContent = meter ? "Meter source" : "Parameter key";
    field("key").setAttribute("list", meter ? "meter-keys" : "parameter-keys");
}

function select(items) {
    selection = items;
    selected = items.length === 1 ? items[0] : undefined;
    copyButton.disabled = !items.length;
    componentSave.disabled = !items.length;
    form.hidden = !selected;
    query("#empty-inspector").hidden = Boolean(items.length);
    selectionTools.hidden = items.length < 2;
    canvas.classList.toggle("multi-selection", items.length > 1);
    query("#selection-count").textContent = `${items.length} controls selected`;
    for (const button of selectionTools.querySelectorAll("[data-distribute]")) button.disabled = items.length < 3;
    for (const item of controls) item.tile.setAttribute("aria-pressed", String(items.includes(item)));
    refreshLayers();
    const control = selected;
    if (canvas.classList.contains("edit-art")) {
        artworkElement.replaceChildren(new Option("Choose artwork", ""),
            ...controls.flatMap((item, index) => model.isPanelArt(item.kind)
                ? [new Option(`${item.label} · ${kinds[item.kind].title}`, index)] : []));
        artworkElement.value = control && model.isPanelArt(control.kind) ? String(controls.indexOf(control)) : "";
    }
    refreshRulePicker();
    if (!control) return;
    for (const key of ["label", "key", "skin"])
        field(key).value = control[key];
    inspectPlacement(control);
    field("rotation").value = control.rotation ?? "";
    query("#knob-meter-settings").hidden = control.kind !== "knob";
    field("show-gain-reduction").checked = control.showGainReduction === true;
    query("#detent-settings").hidden = control.kind !== "knob";
    field("detent-label-mode").value = Array.isArray(control.detentLabels) ? "custom" : control.detentLabels ?? "none";
    field("detent-labels").value = Array.isArray(control.detentLabels) ? control.detentLabels.join("\n") : "";
    refreshDetentFields();
    query("#indicator-settings").hidden = control.kind !== "indicator";
    field("indicator-source").value = control.indicatorSource ?? "parameter";
    field("indicator-threshold").value = control.threshold ?? 1;
    refreshBindingSource(control);
    field("use-accent").checked = Boolean(control.accent);
    field("accent").value = control.accent || theme.accent;
    field("accent").disabled = !control.accent;
    showTypography(control.typography);
    field("visible-when").value = control.visibleWhen ?? "";
    field("enabled-when").value = control.enabledWhen ?? "";
    field("label-key").value = control.labelFrom?.key ?? "";
    field("label-source").value = control.labelFrom?.source ?? "choice";
    field("label-map").value = (control.labelFrom?.labels ?? []).map(({value, label}) => `${value} = ${label}`).join("\n");
    refreshLabelFields();
    field("action-key").value = control.action ?? "";
    field("trigger").value = control.trigger ?? "tap";
    field("hold-ms").value = control.holdMs ?? model.buttonDefaults.holdMs;
    field("repeat-delay").value = control.repeatDelay ?? model.buttonDefaults.repeatDelay;
    field("repeat-ms").value = control.repeatMs ?? model.buttonDefaults.repeatMs;
    field("minus-action").value = control.minusAction ?? "";
    field("plus-action").value = control.plusAction ?? "";
    field("chord-action").value = control.chordAction ?? "";
    field("chord-ms").value = control.chordMs ?? model.buttonDefaults.chordMs;
    refreshActionFields();
    query("#display-settings").hidden = !model.hasDisplayCodes(control.kind);
    query("#segmented-setting").hidden = control.kind !== "stepper";
    field("segmented").checked = control.segmented ?? false;
    field("led-source").value = control.kind === "led" && !control.key ? "static" : control.ledText ? "idle" : "value";
    field("led-text").value = control.ledText ?? "";
    field("hide-led-heading").checked = control.hideHeading ?? false;
    field("display-codes").value = (control.displayCodes ?? []).map(({value, code}) => `${value} = ${code}`).join("\n");
    refreshDisplayFields();
    query("#skin-field").hidden = model.isPanelArt(control.kind);
    query("#image-fit").hidden = control.kind !== "image";
    field("fit").value = control.fit ?? "contain";
    query("#line-options").hidden = control.kind !== "line";
    field("direction").value = control.direction ?? "horizontal";
    field("thickness").value = control.thickness ?? 2;
    field("thickness").disabled = control.kind !== "line";
    query("#artwork").hidden = !model.hasArtwork(control.kind);
    refreshControlArtwork(control);
    refreshAppearanceBrowser();
}

function refreshRulePicker() {
    const choices = controls.flatMap((control, index) => control.visibleWhen || control.enabledWhen || control.labelFrom
        ? [new Option([control.label, control.visibleWhen || control.enabledWhen || control.labelFrom.key].join(" · "), index)]
        : []);
    const picker = query("#rule-element");
    query("#rule-picker").hidden = !choices.length;
    picker.replaceChildren(new Option("Choose control", ""), ...choices);
    const index = String(controls.indexOf(selected));
    picker.value = choices.some(option => option.value === index) ? index : "";
}

function refreshLayers() {
    const order = model.layerOrder(controls);
    order.forEach((control, index) => control.tile.style.setProperty("--element-layer", index + 1));
    const positions = new Map(controls.map((control, index) => [control, index]));
    layerElement.replaceChildren(...order.slice().reverse().map(control =>
        new Option(`${control.label} · ${kinds[control.kind].title}`, positions.get(control))));
    layerElement.disabled = order.length === 0;
    layerElement.value = positions.get(selected) ?? "";
    const index = order.indexOf(selected);
    for (const button of layerButtons) {
        const towardFront = ["front", "forward"].includes(button.dataset.layerMove);
        button.disabled = index < 0 || (towardFront ? index === order.length - 1 : index === 0);
    }
}

function numberLayers(order) {
    order.forEach((control, index) => { control.layer = index + 1; });
}

function moveLayer(command) {
    const layout = controlsOnly();
    const control = layout[controls.indexOf(selected)];
    const order = model.layerOrder(layout);
    const index = order.indexOf(control);
    const destination = {front: order.length - 1, forward: index + 1, backward: index - 1, back: 0}[command];
    if (index < 0 || destination === index || destination < 0 || destination >= order.length) return;
    order.splice(index, 1);
    order.splice(destination, 0, control);
    numberLayers(order);
    if (!fitsLayout(layout)) return;
    const before = snapshot();
    controls.forEach((item, i) => { item.layer = layout[i].layer; });
    refreshLayers();
    record(before);
    status.textContent = "Layer order updated.";
}

function refreshLabelFields() {
    const source = Boolean(field("label-key").value.trim());
    query("#label-source-setting").hidden = !source;
    query("#label-map-setting").hidden = !source || field("label-source").value !== "map";
}

function refreshActionFields() {
    const action = selected?.kind === "action";
    const pair = selected?.kind === "action-pair";
    const hasChord = pair || selected?.kind === "stepper";
    const hold = action && field("trigger").value === "hold";
    const repeat = action && field("trigger").value === "repeat";
    query("#action-settings").hidden = !action;
    query("#hold-settings").hidden = !hold;
    query("#repeat-settings").hidden = !repeat;
    query("#action-pair-settings").hidden = !pair;
    query("#chord-settings").hidden = !hasChord;
    field("hold-ms").disabled = !hold;
    field("repeat-delay").disabled = field("repeat-ms").disabled = !repeat;
    field("chord-ms").disabled = !hasChord;
}

function refreshDisplayFields() {
    const kind = selected?.kind;
    const led = kind === "led";
    const segmented = kind === "stepper" && field("segmented").checked;
    const source = field("led-source").value;
    const staticLed = led && source === "static";
    const needsCharacters = led && source !== "value";
    const hasBinding = Boolean(kind && model.hasBinding(kind) && !staticLed);
    field("key").required = hasBinding;
    field("key").disabled = staticLed;
    query("#binding-field").hidden = !hasBinding;
    query("#led-source-setting").hidden = !led;
    query("#led-text-setting").hidden = !needsCharacters && !segmented;
    query("#led-heading-setting").hidden = !led && !segmented;
    field("led-text").required = needsCharacters;
    query("#bound-display-settings").hidden = staticLed;
    refreshDisplayChoices();
}

function refreshDetentFields() {
    const custom = selected?.kind === "knob" && field("detent-label-mode").value === "custom";
    query("#custom-detent-setting").hidden = query("#detent-help").hidden = !custom;
    field("detent-labels").disabled = !custom;
}

function refreshDisplayChoices() {
    const details = query("#display-choices");
    const parameter = selected && !field("key").disabled && model.hasDisplayCodes(selected.kind)
        ? catalog?.find(parameter => parameter.key === field("key").value.trim()) : undefined;
    const choices = parameter?.choices ?? [];
    details.hidden = !choices.length;
    const fields = choices.slice(0, 128).flatMap((choice, index) => {
        const value = document.createElement("dt");
        const label = document.createElement("dd");
        value.textContent = String(parameter.minimum + index);
        label.textContent = choice;
        return [value, label];
    });
    details.querySelector("dl").replaceChildren(...fields);
}

function additive(event) {
    return multiSelect.getAttribute("aria-pressed") === "true" || event.shiftKey || event.ctrlKey || event.metaKey;
}

function toggleControl(control) {
    select(selection.includes(control) ? selection.filter(item => item !== control) : [...selection, control]);
}

multiSelect.onclick = () => multiSelect.setAttribute("aria-pressed",
    String(multiSelect.getAttribute("aria-pressed") !== "true"));

function placement(control) {
    return grid === phoneGrid ? (control.phone ?? phoneBoxes.get(control)) : control;
}

function inspectPlacement(control) {
    const box = placement(control);
    if (!box) return;
    field("column").value = Number((box.x + 1).toPrecision(15));
    field("row").value = Number((box.y + 1).toPrecision(15));
    field("width").value = box.width;
    field("height").value = box.height;
    field("column").max = field("width").max = grid.columns;
    field("row").max = grid.rows;
    field("height").max = grid.maxHeight;
    query("#auto-phone-position").hidden = grid !== phoneGrid || !control.phone;
}

function setPlacements(items, boxes) {
    const next = boxes.map(box => model.constrain(box, grid));
    if (items.every((control, i) => {
        const current = placement(control);
        const box = next[i];
        return current.x === box.x && current.y === box.y && current.width === box.width && current.height === box.height;
    })) return;
    items.forEach((control, i) => {
        if (grid === phoneGrid) control.phone = next[i];
        else Object.assign(control, next[i]);
    });
}

function position(tile, box) {
    tile.style.left = `${100 * box.x / grid.columns}%`;
    tile.style.top = `${100 * box.y / visibleRows}%`;
    tile.style.width = `${100 * box.width / grid.columns}%`;
    tile.style.height = `${100 * box.height / visibleRows}%`;
}

function refreshCanvas() {
    const phone = grid === phoneGrid;
    const boxes = phone ? model.phonePlacements(controls) : controls;
    phoneBoxes.clear();
    if (phone) boxes.forEach((box, index) => phoneBoxes.set(controls[index], box));
    const extent = boxes.reduce((maximum, box) => Math.max(maximum, box.y + box.height), 0);
    visibleRows = phone ? Math.min(grid.rows, Math.max(8, Math.ceil(extent) + 3)) : grid.rows;
    canvas.style.setProperty("--columns", grid.columns);
    canvas.style.setProperty("--rows", visibleRows);
    canvasFrame.dataset.size = phone ? "phone" : "wide";
    boxes.forEach((box, index) => {
        controls[index].tile.dataset.lookIndex = index;
        position(controls[index].tile, box);
    });
    const functionalBoxes = boxes.flatMap((box, index) =>
        model.isPanelArt(controls[index].kind) ? [] : [{box, rule: controls[index].visibleWhen}]);
    query("#overlap-status").hidden = !functionalBoxes.some((entry, i) =>
        functionalBoxes.slice(i + 1).some(other => model.overlaps(entry.box, other.box) &&
            !model.variantsDisjoint(entry.rule, other.rule)));
    query("#reset-phone-layout").hidden = !phone;
    query("#reset-phone-layout").disabled = !controls.some(control => control.phone);
    query("#phone-help").hidden = !phone;
    if (selected) inspectPlacement(selected);
}

function paint(control) {
    const {tile, label, kind, skin, accent, artwork} = control;
    tile.dataset.skin = skin;
    tile.style.transform = control.rotation ? `rotate(${control.rotation}deg)` : "";
    if (kind === "line") {
        tile.dataset.direction = control.direction ?? "horizontal";
        tile.style.setProperty("--line-thickness", `${control.thickness ?? 2}px`);
    }
    tile.style.setProperty("--tile-accent", accent || "var(--accent)");
    tile.setAttribute("aria-label", `${label} · ${kind}`);
    tile.querySelector(".tile-label").textContent = label;
    runtime.paintTypography(tile, control.typography, model.typographyFamilies);
    const hardware = Boolean(artwork && (control.artworkMode || model.hasDisplayArtwork(kind) || model.hasSwitchArtwork(kind) || kind === "indicator"));
    tile.toggleAttribute("data-hardware-artwork", hardware);
    paintImage(tile.querySelector("img"), artwork, kind === "image" ? control.fit ?? "contain" : hardware ? "contain" : "cover");
}

function cellAt(event) {
    const rect = canvas.getBoundingClientRect();
    return {
        x: grid.columns * (event.clientX - rect.left - canvas.clientLeft) / canvas.clientWidth,
        y: visibleRows * (event.clientY - rect.top - canvas.clientTop) / canvas.clientHeight
    };
}

const finePosition = value => Math.round(value * 10) / 10;

function dragControl(control, startEvent) {
    if (startEvent.button !== 0 || !startEvent.isPrimary) return;
    startEvent.preventDefault();
    const {tile} = control;
    const pointer = startEvent.pointerId;
    const dragGrid = grid;
    const snap = snapPlacement.checked;
    const start = cellAt(startEvent);
    const extend = additive(startEvent);
    const items = selection.includes(control) ? selection : extend ? [...selection, control] : [control];
    const originals = items.map(placement);
    const original = originals[0];
    const rect = tile.getBoundingClientRect();
    const radians = (control.rotation ?? 0) * Math.PI / 180;
    const sine = Math.sin(radians);
    const cosine = Math.cos(radians);
    const localPoint = (x, y) => ({x: x * cosine + y * sine, y: y * cosine - x * sine});
    const corner = localPoint(startEvent.clientX - rect.left - rect.width / 2,
        startEvent.clientY - rect.top - rect.height / 2);
    const resizing = selected === control && !extend && items.length === 1 &&
        tile.offsetWidth / 2 - corner.x <= 17 && tile.offsetHeight / 2 - corner.y <= 17;
    let draft = null;
    tile.focus({preventScroll: true});
    tile.setPointerCapture(pointer);
    tile.onpointermove = event => {
        if (event.pointerId !== pointer || grid !== dragGrid) return;
        const next = cellAt(event);
        let dx = next.x - start.x, dy = next.y - start.y;
        if (resizing && control.rotation) {
            const delta = localPoint(event.clientX - startEvent.clientX, event.clientY - startEvent.clientY);
            dx = grid.columns * delta.x / canvas.clientWidth;
            dy = visibleRows * delta.y / canvas.clientHeight;
        }
        const quantize = resizing || snap ? Math.round : finePosition;
        dx = quantize(dx);
        dy = quantize(dy);
        if (!draft && !dx && !dy) return;
        draft = resizing ? [resizedBox(original, dx, dy)] : model.moveBoxes(originals, grid, dx, dy);
        items.forEach((item, i) => position(item.tile, draft[i]));
    };
    tile.onpointerup = event => {
        if (event.pointerId !== pointer || grid !== dragGrid || !tile.isConnected) return;
        if (!draft) {
            if (extend) toggleControl(control);
            else select([control]);
            return;
        }
        select(items);
        const before = snapshot();
        setPlacements(items, draft);
        record(before);
    };
    tile.onlostpointercapture = event => {
        if (event.pointerId !== pointer) return;
        tile.onpointermove = tile.onpointerup = null;
        for (const item of items) if (item.tile.isConnected) position(item.tile, placement(item));
    };
}

function resizedBox(box, dx, dy) {
    return model.constrain({...box,
        width: Math.min(Math.floor(grid.columns - box.x), box.width + dx),
        height: Math.min(Math.floor(grid.rows - box.y), box.height + dy)
    }, grid);
}

function add(data) {
    const tile = document.createElement("button");
    tile.type = "button";
    tile.className = "tile";
    tile.dataset.kind = data.kind;
    tile.toggleAttribute("data-panel-art", model.isPanelArt(data.kind));
    tile.innerHTML = '<img alt="" hidden><span class="tile-label"></span><span class="tile-kind"></span>';
    runtime.addAppearanceLayers(tile);
    const control = {...data, ...model.constrain(data, wideGrid), tile};
    controls.push(control);
    canvas.append(tile);
    tile.querySelector(".tile-kind").textContent = kinds[control.kind].title;
    paint(control);
    tile.onclick = event => {
        if (event.detail !== 0 || event.pointerType) return;
        if (additive(event)) toggleControl(control);
        else select([control]);
    };
    tile.onpointerdown = event => dragControl(control, event);
    tile.onkeydown = event => controlKey(control, event);
    return control;
}

function controlKey(control, event) {
    const items = selection.includes(control) ? selection : [control];
    const key = event.key.toLowerCase();
    const command = event.ctrlKey || event.metaKey;
    if ((key === " " || key === "enter") && additive(event)) {
        event.preventDefault();
        if (!event.repeat) toggleControl(control);
    } else if (key === "delete" || key === "backspace") {
        event.preventDefault();
        remove(items);
    } else if (command && key === "d") {
        event.preventDefault();
        duplicate(items);
    } else if (command && key === "a") {
        event.preventDefault();
        select([...controls]);
    } else if (key === "escape") {
        select([]);
    } else {
        const direction = {arrowleft: [-1, 0], arrowright: [1, 0], arrowup: [0, -1], arrowdown: [0, 1]}[key];
        if (!direction || command || event.altKey) return;
        event.preventDefault();
        if (event.shiftKey && items.length > 1) return;
        select(items);
        const before = snapshot();
        const boxes = items.map(placement);
        const delta = snapPlacement.checked ? direction : direction.map(value => value / 10);
        setPlacements(items, event.shiftKey ? [resizedBox(boxes[0], ...direction)] : model.moveBoxes(boxes, grid, ...delta));
        record(before);
        if (grid === phoneGrid) control.tile.scrollIntoView({block: "nearest"});
    }
}

function starter(kind) {
    const {width, height, title} = kinds[kind];
    let parameter;
    const choices = catalog ?? [];
    if (kind === "choice") parameter = choices.find(entry => entry.choices.length > 2) ?? choices.find(entry => entry.choices.length);
    if (kind === "led") parameter = choices.find(entry => entry.choices.length) ??
        choices.find(entry => Number.isInteger(entry.minimum) && Number.isInteger(entry.step) && model.stepCount(entry));
    if (["toggle", "momentary", "indicator"].includes(kind)) parameter = choices.find(model.twoState);
    if (kind === "stepper") parameter = choices.find(entry => entry.choices.length && model.stepCount(entry)) ??
        choices.find(entry => Number.isInteger(entry.minimum) && Number.isInteger(entry.step) && model.stepCount(entry)) ??
        choices.find(entry => model.stepCount(entry));
    if (!parameter && kind !== "stepper") parameter = choices.find(entry => entry.key === "gain") ?? choices[0];
    const key = model.hasParameter(kind) ? (parameter?.key ?? ({toggle: "bypass", indicator: "bypass", momentary: "gate", stepper: "code", led: "code"}[kind] ?? "gain"))
        : kind === "meter" ? "output-peak" : "";
    const label = model.hasParameter(kind) ? ((parameter?.name || ({bypass: "Bypass", gate: "Gate", code: "Code"}[key] ?? "Gain")).slice(0, 80))
        : kind === "meter" ? "Output Peak" : title;
    const skin = {knob: "field", fader: "studio"}[kind] ?? "modern";
    const defaults = kind === "action" ? {action: "factory-recall", trigger: "tap"} :
        kind === "action-pair" ? {minusAction: "previous-patch", plusAction: "next-patch"} : {};
    const indicator = kind === "indicator" ? model.indicatorSettings({kind, threshold: parameter?.maximum}) : undefined;
    return {kind, key, label, width, height, skin, accent: "", artwork: "", ...defaults, ...indicator};
}

function placeNew(data, point, phoneSize) {
    const occupied = controls.filter(control => model.isPanelArt(control.kind) === model.isPanelArt(data.kind));
    const widePoint = grid === wideGrid && point ? point : model.firstOpenPlace(data, occupied);
    const result = {...data, ...widePoint};
    if (grid === phoneGrid) {
        const origin = point ?? model.firstOpenPlace(phoneSize, occupied.map(placement), phoneGrid);
        result.phone = model.constrain({...origin, ...phoneSize}, phoneGrid);
    }
    insertControls([result]);
}

function addControl(kind, point) {
    if (Object.hasOwn(meterStarters, kind)) {
        placeNew({...starter("meter"), ...meterStarters[kind], key: kind}, point, model.phoneSize("meter"));
    } else {
        placeNew(starter(kind), point, model.phoneSize(kind));
    }
}

function duplicate(items) {
    if (!items.length) return;
    if (controls.length + items.length > model.maxControls) {
        status.textContent = `A layout can contain up to ${model.maxControls} controls.`;
        return;
    }
    const phone = grid === phoneGrid;
    const boxes = model.findGroupPlacement(items.map(placement), controls.map(placement), grid);
    if (!boxes) {
        status.textContent = `Make room to duplicate the selection on the ${phone ? "phone" : "wide"} grid.`;
        return;
    }
    const wide = phone ? model.findGroupPlacement(items, controls, wideGrid) : boxes;
    const occupied = [...controls];
    let wideOverlap = false;
    const copies = items.map(({tile, phone: prior, ...data}, i) => {
        const box = wide?.[i] ?? {...data, ...model.firstOpenPlace(data, occupied)};
        wideOverlap ||= occupied.some(other => model.overlaps(box, other));
        occupied.push(box);
        const copy = {...data, x: box.x, y: box.y};
        if (phone) copy.phone = boxes[i];
        return copy;
    });
    if (!insertControls(copies)) return;
    status.textContent = wideOverlap ? "Duplicated. Check overlapping controls on the wide grid." :
        items.length === 1 ? "Control duplicated." : `${items.length} controls duplicated.`;
}

function fitsLayout(layout) {
    if (encoder.encode(model.serialize(layout, theme, catalog, programs)).length <= model.maxProjectBytes) return true;
    status.textContent = "This edit would take the layout over 2 MiB.";
    return false;
}

function insertControls(copies) {
    if (controls.length + copies.length > model.maxControls) {
        status.textContent = `A layout can contain up to ${model.maxControls} controls.`;
        return false;
    }
    const layout = controlsOnly();
    const combined = [...layout, ...copies];
    const layered = combined.some(control => control.layer !== undefined);
    if (layered) numberLayers([...model.layerOrder(layout), ...model.layerOrder(copies)]);
    if (!fitsLayout(combined)) return false;
    const before = snapshot();
    if (layered) controls.forEach((control, index) => { control.layer = layout[index].layer; });
    const added = copies.map(add);
    select(added);
    record(before);
    added[0].tile.focus();
    return true;
}

function selectedControls() {
    const phone = model.phonePlacements(controls);
    const chosen = new Set(selection);
    const copies = [];
    controls.forEach((control, index) => {
        if (!chosen.has(control)) return;
        const {tile, ...data} = control;
        copies.push({...data, phone: phone[index]});
    });
    return copies;
}

function captureClipboard() {
    try {
        localClipboard = model.writeClipboard(selectedControls());
        return localClipboard;
    } catch (error) {
        status.textContent = error.message;
        return "";
    }
}

function pasteControls(text) {
    let items;
    try {
        items = model.readClipboard(text);
    } catch (error) {
        status.textContent = error.message;
        return;
    }
    if (placeCopiedControls(items, "paste these controls"))
        status.textContent = items.length === 1 ? "Control pasted." : `${items.length} controls pasted.`;
}

function placeCopiedControls(items, action) {
    const wide = model.findGroupPlacement(items, controls, wideGrid);
    const phone = model.findGroupPlacement(model.phonePlacements(items), model.phonePlacements(controls), phoneGrid);
    if (!wide || !phone) {
        status.textContent = `Make room on the ${wide ? "phone" : "wide"} grid to ${action}.`;
        return false;
    }
    const copies = items.map((control, i) => ({...control, ...wide[i], phone: phone[i]}));
    return insertControls(copies);
}

function showComponentBindings() {
    const component = components.get(componentList.value);
    const rows = [];
    const add = (key, kind) => {
        const label = document.createElement("label");
        label.textContent = kind + " " + key;
        const input = document.createElement("input");
        input.value = key;
        input.dataset.key = key;
        input.dataset.binding = kind;
        input.maxLength = 80;
        if (kind === "Parameter") input.setAttribute("list", "parameter-keys");
        label.append(input);
        rows.push(label);
    };
    if (component) {
        model.parameterKeys(component.controls).forEach(key => add(key, "Parameter"));
        new Set(model.actionBindings(component.controls).map(binding => binding.key)).forEach(key => add(key, "Action"));
    }
    componentBindings.replaceChildren(...rows);
    for (const id of ["insert", "export", "remove"]) query("#component-" + id).disabled = !component;
}

function refreshComponents(name) {
    const names = [...components.keys()];
    componentList.replaceChildren(...(names.length ? names : ["No saved components"]).map(value =>
        new Option(value, names.length ? value : "")));
    if (name) componentList.value = name;
    showComponentBindings();
}

function persistComponents() {
    try {
        localStorage.setItem(componentStorage, JSON.stringify([...components.values()]));
        return "";
    } catch {
        return " This browser could not save the library. Export components to keep them.";
    }
}

function addComponent(component) {
    if (components.has(component.name)) throw new Error("A component with this name already exists.");
    if (components.size >= 32) throw new Error("The component library can hold up to 32 components.");
    components.set(component.name, component);
    refreshComponents(component.name);
    status.textContent = component.name + " saved." + persistComponents();
}

componentList.onchange = showComponentBindings;
componentSave.onclick = () => applyArtwork(() => addComponent(
    model.namedComponent(query("#component-name").value, selectedControls())));
query("#component-insert").onclick = () => applyArtwork(() => {
    const component = components.get(componentList.value);
    const collect = kind => new Map([...componentBindings.querySelectorAll("input")]
        .filter(input => input.dataset.binding === kind)
        .map(input => [input.dataset.key, input.value]));
    const controls = model.instantiateComponent(component, collect("Parameter"), collect("Action"));
    if (placeCopiedControls(controls, "insert the component")) status.textContent = component.name + " inserted.";
});
query("#component-export").onclick = () => {
    const component = components.get(componentList.value);
    download(JSON.stringify(component), "application/json", "cell-component.json");
};
query("#component-remove").onclick = () => {
    components.delete(componentList.value);
    refreshComponents();
    status.textContent = "Component removed." + persistComponents();
};
bindFile(query("#component-import"), query("#component-file"), async file => {
    if (file.size > model.maxProjectBytes) throw new Error("The component file exceeds 2 MiB.");
    addComponent(model.readComponent(await file.text()));
});

function isTextInput(target) {
    return target instanceof HTMLElement && (target.isContentEditable || target.matches("input,select,textarea"));
}

document.addEventListener("copy", event => {
    if (!selection.length || !event.clipboardData || isTextInput(event.target) || window.getSelection()?.isCollapsed === false) return;
    const text = captureClipboard();
    if (!text) return;
    event.preventDefault();
    event.clipboardData.setData("text/plain", text);
    preferLocalClipboard = false;
    status.textContent = selection.length === 1 ? "Control copied." : `${selection.length} controls copied.`;
});

document.addEventListener("paste", event => {
    if (!event.clipboardData || isTextInput(event.target)) return;
    const text = event.clipboardData.getData("text/plain");
    if (!text) return;
    event.preventDefault();
    pasteControls(text);
});

copyButton.onclick = async () => {
    const text = captureClipboard();
    if (!text) return;
    try {
        if (navigator.clipboard?.writeText) {
            await navigator.clipboard.writeText(text);
            if (text === localClipboard) {
                preferLocalClipboard = false;
                status.textContent = "Selection copied to the clipboard.";
            }
            return;
        }
    } catch {
        // The tab clipboard remains available when the browser declines access.
    }
    if (text === localClipboard) {
        preferLocalClipboard = true;
        status.textContent = "Selection copied in this tab. Use Ctrl+C or Cmd+C to copy for other tabs.";
    }
};

pasteButton.onclick = async () => {
    if (preferLocalClipboard) {
        pasteControls(localClipboard);
        return;
    }
    let text;
    try {
        text = await navigator.clipboard?.readText();
    } catch {
        // Use the tab clipboard when the browser declines access.
    }
    if (text !== undefined) pasteControls(text);
    else if (localClipboard) pasteControls(localClipboard);
    else status.textContent = "Use Ctrl+V or Cmd+V to paste from the clipboard.";
};

function remove(items) {
    if (!items.length) return;
    const before = snapshot();
    const index = Math.min(...items.map(control => controls.indexOf(control)));
    for (const control of items) control.tile.remove();
    const kept = controls.filter(control => !items.includes(control));
    controls.splice(0, controls.length, ...kept);
    const next = controls[Math.min(index, controls.length - 1)];
    select(next ? [next] : []);
    (next?.tile ?? query("[data-kind]")).focus();
    record(before);
}

canvas.ondragover = event => event.preventDefault();
canvas.ondrop = event => {
    event.preventDefault();
    const kind = event.dataTransfer.getData("text/plain");
    const point = cellAt(event);
    const quantize = snapPlacement.checked ? Math.floor : finePosition;
    const target = {x: quantize(point.x), y: quantize(point.y)};
    const payload = event.dataTransfer.getData(assetDrag);
    if (payload) {
        applyArtwork(() => {
            const [type, id] = JSON.parse(payload);
            if (["asset", "stock", "style"].includes(type)) placeAppearance(type, id,
                controls.find(control => control.tile === event.target.closest(".tile")), target);
        });
    } else if (Object.hasOwn(kinds, kind) || Object.hasOwn(meterStarters, kind)) addControl(kind, target);
};
canvas.onclick = event => { if (event.target === canvas) select([]); };
editArt.onclick = () => {
    const editing = canvas.classList.toggle("edit-art");
    editArt.setAttribute("aria-pressed", String(editing));
    query("#artwork-picker").hidden = !editing;
    select(selection.filter(control => model.isPanelArt(control.kind) === editing));
};
artworkElement.onchange = () => {
    select(artworkElement.value === "" ? [] : [controls[Number(artworkElement.value)]]);
};
layerElement.onchange = () => {
    if (layerElement.value !== "") select([controls[Number(layerElement.value)]]);
};
for (const button of layerButtons) button.onclick = () => {
    moveLayer(button.dataset.layerMove);
    if (button.disabled) layerElement.focus();
};
for (const button of document.querySelectorAll("[data-duplicate]")) button.onclick = () => duplicate(selection);
for (const button of document.querySelectorAll("[data-remove]")) button.onclick = () => remove(selection);
query("#clear-selection").onclick = () => { select([]); multiSelect.focus(); };
for (const button of selectionTools.querySelectorAll("[data-align]")) button.onclick = () => {
    const before = snapshot();
    setPlacements(selection, model.alignBoxes(selection.map(placement), button.dataset.align));
    record(before);
};
for (const button of selectionTools.querySelectorAll("[data-distribute]")) button.onclick = () => {
    const boxes = model.distributeBoxes(selection.map(placement), button.dataset.distribute);
    if (!boxes) {
        status.textContent = "Move the selected controls farther apart to distribute them.";
        return;
    }
    const before = snapshot();
    setPlacements(selection, boxes);
    record(before);
};
field("indicator-source").onchange = () => {
    if (selected?.kind !== "indicator") return;
    const source = field("indicator-source").value;
    const parameter = source === "parameter" ? catalog?.find(model.twoState) : undefined;
    field("key").value = source === "meter" ? "output-peak" : (parameter?.key ?? "bypass");
    field("indicator-threshold").value = model.indicatorSettings({
        kind: "indicator", indicatorSource: source, threshold: parameter?.maximum
    }).threshold;
    refreshBindingSource({kind: "indicator", indicatorSource: source});
};
field("use-accent").onchange = () => { field("accent").disabled = !field("use-accent").checked; };
field("key").oninput = refreshDisplayChoices;
field("detent-label-mode").onchange = refreshDetentFields;
field("led-source").onchange = field("segmented").onchange = refreshDisplayFields;
field("trigger").onchange = refreshActionFields;
field("label-key").oninput = field("label-source").onchange = refreshLabelFields;
query("#rule-element").onchange = event => {
    if (event.target.value === "") return;
    const control = controls[Number(event.target.value)];
    select([control]);
    control.tile.focus();
};
form.onsubmit = event => {
    event.preventDefault();
    if (!selected) return;
    const label = model.readLabel(field("label").value.trim());
    const {kind} = selected;
    const key = field("key").required ? field("key").value.trim() : "";
    if (!label || (field("key").required && !model.validText(key))) {
        status.textContent = !label ? "Enter a label of up to 240 characters and eight lines." : "Enter a valid binding key.";
        return;
    }
    let displayCodes;
    let button;
    let rules;
    let typography;
    let indicator;
    let led;
    let detentLabels;
    let rotation;
    const segmented = kind === "stepper" && field("segmented").checked;
    const hasLed = kind === "led" || segmented;
    const hasLedText = segmented || (kind === "led" && field("led-source").value !== "value");
    try {
        rotation = model.readRotation(field("rotation").value === "" ? 0 : field("rotation").valueAsNumber);
        if (kind === "knob") {
            const mode = field("detent-label-mode").value;
            if (mode !== "none") detentLabels = model.readDetentLabels(mode === "choices"
                ? mode : field("detent-labels").value.split(/\r?\n/));
        }
        if (model.hasDisplayCodes(kind) && key) displayCodes = model.parseDisplayCodes(field("display-codes").value);
        const ledText = field("led-text").value;
        led = model.ledSettings({kind, key, segmented,
            ledText: hasLedText && (ledText || kind === "led") ? ledText : undefined,
            hideHeading: hasLed && field("hide-led-heading").checked ? true : undefined});
        button = model.buttonSettings(selected.kind, {
            action: field("action-key").value.trim(), trigger: field("trigger").value,
            holdMs: field("hold-ms").valueAsNumber, repeatDelay: field("repeat-delay").valueAsNumber,
            repeatMs: field("repeat-ms").valueAsNumber,
            minusAction: field("minus-action").value.trim(), plusAction: field("plus-action").value.trim(),
            chordAction: field("chord-action").value.trim(), chordMs: field("chord-ms").valueAsNumber
        });
        const labelKey = field("label-key").value.trim();
        const source = field("label-source").value;
        const labelFrom = labelKey ? {key: labelKey, source,
            labels: source === "map" ? model.parseLabelMap(field("label-map").value) : undefined} : undefined;
        rules = model.ruleSettings({visibleWhen: field("visible-when").value, enabledWhen: field("enabled-when").value, labelFrom});
        if (kind === "indicator") indicator = model.indicatorSettings({kind, indicatorSource: field("indicator-source").value,
            threshold: field("indicator-threshold").valueAsNumber});
        typography = inspectTypography();
    } catch (error) {
        status.textContent = error.message;
        if (!displayCodes && model.hasDisplayCodes(kind) && key) field("display-codes").focus();
        return;
    }
    const before = snapshot();
    setPlacements([selected], [{
        x: field("column").valueAsNumber - 1, y: field("row").valueAsNumber - 1,
        width: field("width").valueAsNumber, height: field("height").valueAsNumber
    }]);
    Object.assign(selected, {
        label, key, skin: field("skin").value,
        accent: field("use-accent").checked ? field("accent").value : ""
    });
    for (const name of ["action", "trigger", "holdMs", "repeatDelay", "repeatMs", "minusAction", "plusAction", "chordAction", "chordMs"])
        delete selected[name];
    for (const name of ["visibleWhen", "enabledWhen", "labelFrom", "ledText", "hideHeading"]) delete selected[name];
    Object.assign(selected, button, rules, led, indicator);
    if (typography) selected.typography = typography;
    else delete selected.typography;
    if (selected.kind === "image") selected.fit = field("fit").value;
    if (selected.kind === "line") {
        selected.direction = field("direction").value;
        selected.thickness = field("thickness").valueAsNumber;
    }
    if (displayCodes?.length) selected.displayCodes = displayCodes;
    else delete selected.displayCodes;
    if (kind === "knob" && field("show-gain-reduction").checked) selected.showGainReduction = true;
    else delete selected.showGainReduction;
    if (detentLabels) selected.detentLabels = detentLabels;
    else delete selected.detentLabels;
    if (rotation) selected.rotation = rotation;
    else delete selected.rotation;
    if (segmented) selected.segmented = true;
    else delete selected.segmented;
    paint(selected);
    select([selected]);
    record(before);
    status.textContent = "Control updated.";
};
function applyPalette(colors) {
    const active = model.activeAppearanceTheme(presentation);
    if (active) {
        const authored = presentation.themes[presentation.activeTheme];
        const themes = {...presentation.themes, [presentation.activeTheme]: {...authored, colors: {...authored.colors, ...colors}}};
        setPresentation(model.readPresentation({...presentation, themes}), true);
    } else {
        const before = snapshot();
        theme = {...theme, ...colors};
        record(before);
    }
}
themeForm.onchange = () => applyArtwork(() => applyPalette(Object.fromEntries(new FormData(themeForm))));
query("#reset-theme").onclick = () => applyArtwork(() => applyPalette(model.defaultTheme));

function restore(state) {
    ++layoutVersion;
    controls.length = 0;
    canvas.replaceChildren(backgroundImage);
    theme = state.theme;
    presentation = state.presentation ?? model.readPresentation();
    catalog = state.catalog;
    programs = state.programs;
    previewProgram = undefined;
    for (const data of state.layout) add(data);
    select(state.selection.map(index => controls[index]).filter(Boolean));
    refreshProject();
}
query("#layout-size").onchange = event => {
    const mode = event.target.value;
    grid = mode === "phone" ? phoneGrid : wideGrid;
    canvasFrame.scrollTop = 0;
    refreshCanvas();
    setPreviewSize(mode);
};
query("#auto-phone-position").onclick = () => {
    const before = snapshot();
    delete selected.phone;
    record(before);
};
query("#reset-phone-layout").onclick = () => {
    const before = snapshot();
    for (const control of controls) delete control.phone;
    record(before);
    status.textContent = "Phone layout reset to automatic placement.";
};
function loadShowcase(layout, colors, parameters, selection, message, looks) {
    const before = snapshot();
    const project = model.readProject(model.serialize(layout, colors, parameters, null, looks));
    previewValues.clear();
    restore({layout: project.controls, theme: project.theme, presentation: project.presentation, catalog: project.catalog, programs: null, selection});
    record(before);
    togglePreview(true);
    status.textContent = message;
}
query("#showcase").onclick = () => loadShowcase(model.showcase, model.defaultTheme, null, [1],
    "Historical controls showcase loaded.");
const hardwareStyles = {
    studio: {label: "Studio hardware", background: "#1d272e", surface: "#263039", ink: "#eef4ef", lamp: "#ffd38a"},
    british: {label: "British broadcast", background: "#182733", surface: "#243b4a", ink: "#eff6fa", lamp: "#f5dbad"},
    soviet: {label: "Soviet-era laboratory", background: "#282d24", surface: "#414638", ink: "#f1edd2", lamp: "#ffbf79"},
    german: {label: "German precision", background: "#252b2e", surface: "#363f44", ink: "#f1f4f4", lamp: "#a8e6f3"},
    field: {label: "Field communications", background: "#252b20", surface: "#363e2e", ink: "#f1e8ce", lamp: "#fae49e"},
    tape: {label: "Tape studio", background: "#202825", surface: "#293631", ink: "#e6e8d9", lamp: "#e8c17b"}
};
const hardwareStyle = query("#hardware-style");
for (const [key, {label}] of Object.entries(hardwareStyles)) hardwareStyle.add(new Option(label, key));
hardwareStyle.add(new Option("Field indicators", "field-indicators"));

function loadFieldIndicators() {
    const switches = CellDesignerArtwork.switch;
    const [ruby, amber, green, red] = CellDesignerArtwork.indicator;
    const backgroundArtwork = CellDesignerArtwork.panel.find(asset => asset.family === "field").artwork;
    const parameters = model.readCatalog({type: "parameters", parameters: [
        {key: "monitor", name: "Monitor", minimum: 0, maximum: 1, step: 1, value: 1, unit: ""},
        {key: "audition", name: "Audition", minimum: 0, maximum: 1, step: 1, value: 0, unit: ""},
        {key: "effect-trigger", name: "Effect trigger", minimum: 0, maximum: 1, step: 1, value: 0, unit: ""}
    ]});
    const lamp = (label, key, x, asset, accent, indicatorSource, threshold) =>
        ({kind: "indicator", label, key, x, y: 0, width: 3, height: 2, artwork: asset.artwork,
            accent, indicatorSource, threshold});
    const button = (kind, label, key, x, name, accent) =>
        ({kind, label, key, x, y: 2, width: 4, height: 2, accent,
            artwork: switches.find(asset => asset.name === name).artwork});
    loadShowcase([
        lamp("READY", "monitor", 0, green, "#b6e56a", "parameter", 1),
        lamp("CAUTION", "output-peak", 3, amber, "#ffbd56", "meter", -23),
        lamp("PEAK WARNING", "output-peak", 6, ruby, "#ff6651", "meter", -15),
        lamp("EFFECT ACTIVE", "effect-trigger", 9, red, "#ff795b", "parameter", 1),
        button("toggle", "MONITOR", "monitor", 0, "Ivory console pushbutton", "#e8d7af"),
        button("momentary", "LAUNCH", "audition", 4, "Guarded crimson pushbutton", "#ff8765"),
        button("momentary", "DETONATE", "effect-trigger", 8, "Red rectangular pushbutton", "#ff735b")
    ], {...model.defaultTheme, background: "#252b20", surface: "#303627", text: "#f1e8ce", backgroundArtwork},
    parameters, [0], "Field indicators showcase loaded.");
}

query("#hardware-showcase").onclick = () => {
    const family = hardwareStyle.value;
    if (family === "field-indicators") {
        loadFieldIndicators();
        return;
    }
    const {label, background, surface, ink, lamp} = hardwareStyles[family];
    const pick = (group, fallback = 0) =>
        CellDesignerArtwork[group].find(asset => asset.family === family) ?? CellDesignerArtwork[group][fallback];
    const panel = pick("panel");
    const knob = pick("knob", 1);
    const fader = pick("fader", 1);
    const display = pick("display");
    const fields = [
        {key: "gain", name: "Input trim", minimum: -60, maximum: 12, step: 0.01, value: -6, unit: "dB"},
        {key: "level", name: "Output level", minimum: -60, maximum: 12, step: 0.01, value: -12, unit: "dB"},
        {key: "mode", name: "Mode", minimum: 0, maximum: 2, step: 1, value: 1, unit: "",
            choices: ["Clean", "Warm", "Bright"]},
        {key: "bypass", name: "Bypass", minimum: 0, maximum: 1, step: 1, value: 0, unit: ""}
    ];
    const control = (kind, label, key, [x, y, width, height], asset, options) => ({
        kind, label, key, x, y, width, height, artwork: asset.artwork, ...options
    });
    const green = "#a0f5bb";
    const layout = [
        control("knob", "Input trim", "gain", [0, 0, 4, 3], knob, {artworkMode: "cap", accent: lamp}),
        control("readout", "Gain", "gain", [0, 3, 2, 1], display, {accent: lamp}),
        control("fader", "Output level", "level", [4, 0, 4, 4], fader, {artworkMode: "cap", accent: lamp}),
        control("stepper", "Mode", "mode", [8, 0, 4, 2], family === "studio" ? pick("display", 2) : display,
            {segmented: true, accent: green, displayCodes: [{value: 0, code: "CL"}, {value: 1, code: "A1"}, {value: 2, code: "br"}]}),
        control("meter", "Output peak", "output-peak", [8, 2, 4, 2], family === "studio" ? pick("display", 1) : display,
            {accent: green}),
        control("toggle", "Bypass", "bypass", [2, 3, 2, 1],
            family === "tape" ? CellDesignerArtwork.switch[0] : pick("switch"), {accent: lamp})
    ];
    if (family === "tape") {
        fields.push({key: "cue", name: "Cue", minimum: 0, maximum: 1, step: 1, value: 0, unit: ""});
        layout.push(
            control("momentary", "Cue", "cue", [0, 4, 6, 2], pick("switch"), {accent: lamp}),
            control("indicator", "Cue active", "cue", [6, 4, 6, 2], pick("indicator"),
                {accent: "#a3e8ff", indicatorSource: "parameter", threshold: 1})
        );
    }
    const parameters = model.readCatalog({type: "parameters", parameters: fields});
    loadShowcase(layout, {...model.defaultTheme, background, surface, text: ink, backgroundArtwork: panel.artwork},
        parameters, [0], label + " showcase loaded.");
};
function stepHistory(source, destination) {
    if (!source.length) return;
    const focusedTile = canvas.contains(document.activeElement);
    destination.push(snapshot());
    restore(source.pop());
    if (focusedTile) (selection[0]?.tile ?? query("[data-kind]")).focus();
}
undoButton.onclick = () => stepHistory(undoStack, redoStack);
redoButton.onclick = () => stepHistory(redoStack, undoStack);
document.addEventListener("keydown", event => {
    if (event.defaultPrevented || event.altKey || !(event.ctrlKey || event.metaKey) ||
        isTextInput(event.target)) return;
    const key = event.key.toLowerCase();
    if (key !== "z" && key !== "y") return;
    event.preventDefault();
    (key === "y" || event.shiftKey ? redoButton : undoButton).click();
});

function download(content, type, filename) {
    const url = URL.createObjectURL(new Blob([content], {type}));
    const link = document.createElement("a");
    link.href = url;
    link.download = filename;
    link.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
}
function bindFile(button, input, action) {
    button.onclick = () => input.click();
    input.onchange = async () => {
        const file = input.files[0];
        if (!file) return;
        button.disabled = true;
        try { await action(file); }
        catch (error) { status.textContent = error instanceof SyntaxError ? "This file is not valid JSON." : error.message; }
        finally { input.value = ""; button.disabled = false; }
    };
}
query("#save").onclick = () => {
    const text = documentText();
    if (encoder.encode(text).length > model.maxProjectBytes) {
        status.textContent = "This layout exceeds 2 MiB. Remove one or more artwork files before saving.";
        return;
    }
    download(text, "application/json", "cell-ui-layout.json");
    saved = text;
    query("#project-state").textContent = "";
    status.textContent = "Layout downloaded.";
};
bindFile(query("#open"), query("#layout-file"), async file => {
    if (file.size > model.maxProjectBytes) throw new Error("The layout file exceeds 2 MiB.");
    const project = model.readProject(await file.text());
    if (documentText() !== saved && !window.confirm("Replace the layout and discard unsaved changes?")) return;
    undoStack.length = redoStack.length = 0;
    previewValues.clear();
    restore({layout: project.controls, theme: project.theme, presentation: project.presentation,
        catalog: project.catalog === undefined ? catalog : project.catalog,
        programs: project.programs === undefined ? programs : project.programs, selection: [0]});
    saved = documentText();
    query("#project-state").textContent = "";
    status.textContent = "Layout opened.";
});

bindFile(query("#load-parameters"), query("#parameter-file"), async file => {
    if (file.size > 512 * 1024) throw new Error("The parameter snapshot exceeds 512 KiB.");
    const value = JSON.parse(await file.text());
    const incoming = model.readCatalog(value);
    const memory = model.readPrograms(value.programs);
    const before = snapshot();
    catalog = incoming;
    programs = memory;
    previewProgram = undefined;
    previewValues.clear();
    record(before);
    status.textContent = `Loaded ${catalog.length} parameters.`;
});
query("#clear-parameters").onclick = () => {
    const before = snapshot();
    catalog = null;
    programs = null;
    previewProgram = undefined;
    previewValues.clear();
    record(before);
};
async function readArtwork(file, panel) {
    const type = /\.svg$/i.test(file.name) && (!file.type || file.type === "application/octet-stream")
        ? "image/svg+xml" : file.type;
    const limit = panel ? model.maxPanelAssetBytes : model.maxAssetBytes;
    const dimension = panel ? 4096 : 2048;
    if (!model.imageType.test(type) || !file.size || file.size > limit)
        throw new Error(`Choose SVG, PNG, JPEG or WebP artwork up to ${panel ? "1 MiB" : "256 KiB"}.`);
    const artwork = await new Promise((resolve, reject) => {
        const reader = new FileReader();
        reader.onload = () => resolve(reader.result);
        reader.onerror = () => reject(new Error("The artwork could not be read."));
        reader.readAsDataURL(type === file.type ? file : new Blob([file], {type}));
    });
    if (!model.validArtwork(artwork, limit))
        throw new Error("Choose valid artwork. SVG artwork must be self-contained and use static elements.");
    const image = new Image();
    image.src = artwork;
    try { await image.decode(); } catch { throw new Error("The artwork could not be decoded."); }
    if (type !== "image/svg+xml" && (image.naturalWidth > dimension || image.naturalHeight > dimension))
        throw new Error(`Raster artwork must be at most ${dimension} × ${dimension} pixels.`);
    return artwork;
}

function setControlArtwork(control, artwork, artworkMode, message) {
    if (artwork && !model.validArtwork(artwork, control.kind === "image" ? model.maxPanelAssetBytes : model.maxAssetBytes))
        throw new Error("Artwork is invalid or too large for that control.");
    const before = snapshot();
    const priorArtwork = control.artwork;
    const priorMode = control.artworkMode;
    Object.assign(control, {artwork, artworkMode});
    if (artwork) {
        const assets = {...presentation.assets};
        model.registerAsset(assets, artwork, control.label);
        presentation = {...presentation, assets};
    }
    if (encoder.encode(documentText()).length > model.maxProjectBytes) {
        Object.assign(control, {artwork: priorArtwork, artworkMode: priorMode});
        presentation = before.presentation;
        throw new Error("This artwork would take the layout over 2 MiB.");
    }
    paint(control);
    if (selected === control) refreshControlArtwork(control);
    record(before);
    status.textContent = message;
}

function setBackgroundArtwork(backgroundArtwork, message) {
    const next = {...theme};
    if (backgroundArtwork) next.backgroundArtwork = backgroundArtwork;
    else delete next.backgroundArtwork;
    if (encoder.encode(model.serialize(controlsOnly(), next, catalog, programs, presentation)).length > model.maxProjectBytes)
        throw new Error("This artwork would take the layout over 2 MiB.");
    const before = snapshot();
    theme = next;
    record(before);
    status.textContent = message;
}

bindFile(query("#load-artwork"), query("#artwork-file"), async file => {
    const control = selected;
    if (!control || !model.hasArtwork(control.kind)) return;
    const artwork = await readArtwork(file, control.kind === "image");
    if (!controls.includes(control)) return;
    setControlArtwork(control, artwork, control.artworkMode, "Artwork embedded in the layout.");
});
query("#artwork-placement").onchange = event => {
    if (selected?.artwork && model.hasCapArtwork(selected.kind))
        applyArtwork(() => setControlArtwork(selected, selected.artwork, event.target.value || undefined, "Artwork placement updated."));
};
query("#clear-artwork").onclick = () => {
    if (selected) setControlArtwork(selected, "", undefined, "Artwork removed.");
};

bindFile(query("#load-background"), query("#background-file"), async file => {
    const version = layoutVersion;
    const artwork = await readArtwork(file, true);
    if (version === layoutVersion) setBackgroundArtwork(artwork, "Background embedded in the layout.");
});
backgroundFit.onchange = () => {
    const before = snapshot();
    theme = {...theme, backgroundFit: backgroundFit.value};
    record(before);
};
clearBackground.onclick = () => setBackgroundArtwork("", "Background removed.");

function renderPreview() {
    previewFrame.srcdoc = CellDesignerRuntime.html(controlsOnly(), theme,
        {catalog, programs: programs && {...programs, active: previewProgram ?? programs.active},
            values: [...previewValues], generation: ++generation, state: query("#appearance-state").value}, presentation);
}

function togglePreview(show) {
    previewPanel.hidden = !show;
    previewButton.setAttribute("aria-expanded", String(show));
    query("#preview-action-status").hidden = true;
    if (show) renderPreview();
    else {
        previewFrame.removeAttribute("srcdoc");
        previewValues.clear();
        previewProgram = undefined;
    }
}
function setPreviewSize(size) {
    query("#preview-size").value = size;
    previewFrame.dataset.size = size;
}

previewButton.onclick = () => togglePreview(previewPanel.hidden);
query("#close-preview").onclick = () => { togglePreview(false); previewButton.focus(); };
query("#preview-size").onchange = event => setPreviewSize(event.target.value);
window.addEventListener("message", event => {
    const message = event.data;
    if (previewPanel.hidden || event.source !== previewFrame.contentWindow || message?.generation !== generation) return;
    if (message.type === "cell-preview-value" && Number.isFinite(message.value) &&
        controls.some(control => model.hasParameterBinding(control) && control.key === message.key))
        previewValues.set(message.key, message.value);
    if (message.type === "cell-preview-program" &&
        programs?.banks.find(bank => bank.number === message.bank)?.programs.some(program => program.number === message.program))
        previewProgram = {bank: message.bank, program: message.program};
    if (message.type === "cell-preview-action" && ["invoke", "press", "release"].includes(message.phase) &&
        model.actionBindings(controls).some(binding => binding.key === message.key)) {
        const action = query("#preview-action-status");
        action.hidden = false;
        action.textContent = `Simulated action ${message.key} (${message.phase})`;
    }
});

function exportIssues() {
    const issues = model.bindingIssues(controls, catalog, programs);
    if (model.parameterKeys(controls).length > 128) issues.push("Cell’s parameter bridge supports up to 128 distinct bindings");
    if (model.actionBindings(controls).length > 128) issues.push("Cell’s command bridge supports up to 128 action bindings");
    return issues;
}
query("#check-bindings").onclick = () => {
    const issues = exportIssues();
    status.textContent = issues.length ? issues.join(". ") + "." :
        !catalog ? "Load a parameter snapshot to verify parameter bindings." :
        !controls.length ? "Add a control to check its binding." : "All parameter bindings match the snapshot.";
};
function queueLivePage() {
    if (!liveDirectory) return;
    ++liveRevision;
    clearTimeout(liveTimer);
    liveTimer = setTimeout(publishLivePage, 200);
}

function liveContent() {
    const layout = controlsOnly();
    if (model.parameterKeys(layout).length > 128 || model.actionBindings(layout).length > 128)
        throw new Error("Live pages can contain up to 128 parameters and 128 actions.");
    return runtime.liveHtml(layout, theme, presentation);
}

async function publishLivePage() {
    if (!liveDirectory || liveWriting) return;
    const directory = liveDirectory;
    const revision = liveRevision;
    liveWriting = true;
    let writable;
    try {
        const content = liveContent();
        if (content !== lastLivePage) {
            const file = await directory.getFileHandle("cell-designer-live.html", {create: true});
            writable = await file.createWritable();
            await writable.write(content);
            await writable.close();
            if (directory === liveDirectory) lastLivePage = content;
        }
        if (directory === liveDirectory) liveStatus.textContent = "Published to " + directory.name;
    } catch (error) {
        if (writable) await writable.abort().catch(() => {});
        if (directory === liveDirectory) liveStatus.textContent = error.message;
    } finally {
        liveWriting = false;
        if (liveDirectory && revision !== liveRevision) queueLivePage();
    }
}

liveButton.onclick = async () => {
    liveStatus.hidden = false;
    if (liveDirectory) {
        liveDirectory = undefined;
        clearTimeout(liveTimer);
        liveButton.setAttribute("aria-pressed", "false");
        liveStatus.textContent = "Live publishing paused.";
        return;
    }
    if (!window.showDirectoryPicker) {
        liveStatus.textContent = "This browser cannot write directly to a folder. Use Export live page.";
        return;
    }
    try {
        liveDirectory = await window.showDirectoryPicker({mode: "readwrite"});
        lastLivePage = undefined;
        liveButton.setAttribute("aria-pressed", "true");
        queueLivePage();
    } catch (error) {
        if (error.name !== "AbortError") liveStatus.textContent = error.message;
    }
};
const themeSelection = query("#appearance-theme");
const assetResults = query("#appearance-results");
const materialFields = query("#appearance-fields");
const assetDrag = "application/x-cell-appearance";
const stockArtwork = new Map(Object.entries(CellDesignerArtwork).flatMap(([group, entries]) =>
    entries.map((asset, index) => [`stock-${group}-${index + 1}`, {...asset, group}])));
let libraryPreview;
const appearanceStyle = document.createElement("style");
document.head.append(appearanceStyle);

function refreshAppearance(onlyPreview = false) {
    const colors = model.displayTheme(theme, presentation);
    const extraColors = query("#appearance-extra-colors");
    extraColors.hidden = extraColors.disabled = !presentation.activeTheme;
    if (!extraColors.hidden)
        for (const field of extraColors.querySelectorAll("input")) field.value = colors[field.name];
    for (const name of Object.keys(model.defaultTheme)) canvas.style.setProperty("--" + name, colors[name]);
    const css = runtime.appearanceCss(controls, presentation, "#canvas > ");
    if (appearanceStyle.textContent !== css) appearanceStyle.textContent = css;
    canvas.toggleAttribute("data-themed", Boolean(presentation.activeTheme));
    if (onlyPreview && !previewPanel.hidden && previewFrame.contentWindow) {
        previewFrame.contentWindow.postMessage({type: "cell-preview-appearance",
            css: runtime.presentationCss(controlsOnly(), theme, presentation),
            fonts: runtime.presentationFonts(presentation), looks: runtime.appearanceData(controlsOnly(), presentation),
            state: query("#appearance-state").value}, "*");
    }
}

let copiedAppearance;
const stackEditor = query("#appearance-stack");
const geometryEditor = query("#appearance-geometry");
const pivotEditor = query("#appearance-pivot");
const pivotFields = [...pivotEditor.querySelectorAll("input")];

const slotMenu = query("#appearance-slot");
const overrideMenu = query("#appearance-override");
for (const role of model.appearanceLayers) slotMenu.add(new Option(role, role));

function refreshLocalAppearance() {
    const target = selected ?? selection[0];
    const look = target && model.appearanceSource(target, presentation);
    const role = slotMenu.value;
    overrideMenu.replaceChildren(new Option("Inherit", ""), new Option("Hide layer", "-hidden"),
        ...Object.keys(look?.theme.materials ?? {}).map(id => new Option(id, id)));
    const local = target?.visualOverrides?.layers;
    overrideMenu.value = local && Object.hasOwn(local, role) ? local[role] ?? "-hidden" : "";
    overrideMenu.disabled = !look;
    query("#appearance-reset-local").disabled = !selection.some(control => control.visualOverrides);
    query("#appearance-detach").disabled = !selected || !look || selected.visualOverrides?.detached;
    query("#appearance-copy-look").disabled = !selected || !look;
    query("#appearance-paste-look").disabled = !copiedAppearance || !selection.length || !model.activeAppearanceTheme(presentation);
    query("#appearance-export-template").disabled = !selected || !look;
    query("#appearance-import-template").disabled = !model.activeAppearanceTheme(presentation);
    query("#appearance-apply-layers").disabled = !selected || !look;
    const displays = query("#appearance-display");
    displays.replaceChildren(new Option("Inherit", ""), ...Object.keys(look?.theme.displays ?? {}).map(id => new Option(id, id)));
    displays.value = target?.visualOverrides?.analysis ?? "";
    stackEditor.value = look?.stack ? JSON.stringify(look.stack, null, 2) : "";
    geometryEditor.value = look?.geometry ? JSON.stringify(look.geometry, null, 2) : "";
    pivotEditor.hidden = look?.kind !== "knob";
    pivotEditor.disabled = !selected || pivotEditor.hidden;
    pivotFields.forEach((field, i) => {field.value = look?.geometry?.pivot?.[i] ?? .5;});
    const origin = look?.sources[role];
    const source = origin ? `${look.layers[role]} · ${origin}` : "No material for this slot";
    query("#appearance-source").textContent = [source, ...(look?.diagnostics ?? [])].join(". ");
}

slotMenu.onchange = refreshLocalAppearance;
pivotEditor.onchange = () => applyArtwork(() => {
    if (pivotFields.some(field => !field.value || !field.checkValidity())) {
        throw new Error("Rotary pivot coordinates must be between 0 and 1.");
    }
    const geometry = JSON.parse(geometryEditor.value.trim() || "{}");
    geometry.pivot = pivotFields.map(field => field.valueAsNumber);
    geometryEditor.value = JSON.stringify(geometry, null, 2);
});
overrideMenu.onchange = () => {
    const before = snapshot();
    for (const control of selection) {
        const local = control.visualOverrides ?? {};
        const layers = {...local.layers};
        if (overrideMenu.value) layers[slotMenu.value] = overrideMenu.value === "-hidden" ? null : overrideMenu.value;
        else delete layers[slotMenu.value];
        control.visualOverrides = {...local, layers};
    }
    record(before, true);
};
query("#appearance-reset-local").onclick = () => {
    const before = snapshot();
    for (const control of selection) delete control.visualOverrides;
    record(before, true);
};
query("#appearance-detach").onclick = () => {
    if (!selected) return;
    const look = model.appearanceSource(selected, presentation);
    if (!look) return;
    const before = snapshot();
    selected.visualOverrides = {detached: true, kind: look.kind, layers: look.layers, states: look.states,
        stack: look.stack, geometry: look.geometry, analysis: look.analysis};
    delete selected.visualStyle;
    record(before, true);
};

query("#appearance-apply-layers").onclick = () => applyArtwork(() => {
    if (!selected) return;
    const before = snapshot();
    const overrides = {...selected.visualOverrides};
    const stack = stackEditor.value.trim();
    const geometry = geometryEditor.value.trim();
    if (stack) overrides.stack = JSON.parse(stack);
    else delete overrides.stack;
    if (geometry) overrides.geometry = JSON.parse(geometry);
    else delete overrides.geometry;
    const display = query("#appearance-display").value;
    if (display) overrides.analysis = display;
    else delete overrides.analysis;
    selected.visualOverrides = model.readLocalAppearance(overrides, model.appearanceKind(selected.kind));
    record(before, true);
});
query("#appearance-copy-look").onclick = () => applyArtwork(() => {
    if (!selected) return;
    copiedAppearance = model.visualTemplate(selected, presentation, selected.label.trim().split(String.fromCharCode(10))[0].slice(0, 80));
    refreshLocalAppearance();
    status.textContent = "Appearance copied.";
});
function useVisualTemplate(text, controlsToUpdate = []) {
    const imported = model.importVisualTemplate(text, presentation);
    if (encoder.encode(model.serialize(controlsOnly(), theme, catalog, programs, imported.presentation)).length > model.maxProjectBytes)
        throw new Error("The template would take this layout over 2 MiB.");
    const style = model.activeAppearanceTheme(imported.presentation).components[imported.id];
    const before = snapshot();
    for (const control of controlsToUpdate) {
        if (!model.matchesAppearance(model.appearanceKind(control.kind), style)) continue;
        control.visualStyle = imported.id;
        delete control.visualOverrides;
    }
    presentation = imported.presentation;
    record(before, true);
}
query("#appearance-paste-look").onclick = () => applyArtwork(() => {
    if (copiedAppearance) useVisualTemplate(copiedAppearance, selection);
    status.textContent = "Appearance pasted.";
});
query("#appearance-save-class").onclick = () => applyArtwork(() => {
    if (!selected) return;
    const id = query("#appearance-class-id").value.trim();
    const name = query("#appearance-class-name").value.trim();
    if (!id || !name) throw new Error("Enter a style ID and name.");
    if (Object.hasOwn(model.activeAppearanceTheme(presentation).components, id))
        throw new Error("This theme already has a style with that ID.");
    useVisualTemplate(model.visualTemplate(selected, presentation, name, id), [selected]);
    status.textContent = "Saved " + id + ".";
});
query("#appearance-export-template").onclick = () => applyArtwork(() => {
    if (!selected) return;
    const name = selected.label.trim().split(String.fromCharCode(10))[0].slice(0, 80);
    download(model.visualTemplate(selected, presentation, name), "application/json", "cell-visual-template.json");
});
bindFile(query("#appearance-import-template"), query("#appearance-template-file"), async file => {
    if (file.size > model.maxProjectBytes) throw new Error("Template exceeds 2 MiB.");
    useVisualTemplate(await file.text(), selection);
});

function refreshAppearanceBrowser() {
    const active = model.activeAppearanceTheme(presentation);
    const term = query("#appearance-search").value.trim().toLowerCase();
    themeSelection.replaceChildren(new Option("Layout colors", ""),
        ...Object.entries(presentation.themes).map(([id, theme]) => new Option(theme.name, id)));
    themeSelection.value = presentation.activeTheme;
    query("#appearance-export").disabled = !Object.keys(presentation.themes).length;
    query("#appearance-native").disabled = !active;
    if (query("#appearance-library").open && (term !== libraryPreview?.term ||
        presentation.assets !== libraryPreview.assets || active !== libraryPreview.active)) {
        libraryPreview = {term, assets: presentation.assets, active};
        const registered = new Set(Object.values(presentation.assets).map(asset => asset.data));
        const entries = [
            ...Object.entries(presentation.assets).map(([id, asset]) => ({id, name: asset.name, type: "asset", asset})),
            ...Object.entries(active?.components ?? {}).map(([id, style]) => ({id, name: style.name, type: "style", style})),
            ...Object.entries(active?.icons ?? {}).map(([id, icon]) => ({id, name: icon.name, type: "icon", icon})),
            ...[...stockArtwork].filter(([, asset]) => !registered.has(asset.artwork))
                .map(([id, asset]) => ({id, name: asset.name, type: "stock", asset: {...asset, data: asset.artwork}}))
        ].filter(entry => (entry.name + " " + entry.id + " " + (entry.style?.kind ?? "artwork") + " " +
            (entry.icon ? entry.icon.category + " " + entry.icon.keywords.join(" ") : ""))
            .toLowerCase().includes(term));
        assetResults.replaceChildren(...entries.map(entry => {
            const button = document.createElement("button");
            button.type = "button";
            button.draggable = entry.type !== "icon";
            button.textContent = entry.name + (entry.style ? ` · ${entry.style.kind}` : "");
            if (entry.asset || entry.icon) {
                const image = document.createElement("img");
                image.alt = "";
                image.loading = "lazy";
                image.src = entry.asset?.data ?? model.iconDataUrl(entry.icon, active.colors[entry.icon.color] ?? entry.icon.color);
                if (entry.icon) image.style.setProperty("--artwork-preview-size", query("#appearance-icon-size").value + "px");
                button.prepend(image);
            }
            button.onclick = () => applyArtwork(() => placeAppearance(entry.type, entry.id, selected));
            button.ondragstart = event => event.dataTransfer.setData(assetDrag, JSON.stringify([entry.type, entry.id]));
            return button;
        }));
        const dependencies = new Map();
        for (const [id, material] of Object.entries(active?.materials ?? {})) {
            for (const [role, asset] of [["artwork", material.asset], ["mask", material.mask], ["texture", material.texture?.asset]]) {
                if (!asset) continue;
                if (!dependencies.has(asset)) dependencies.set(asset, []);
                dependencies.get(asset).push(`${id} (${role})`);
            }
        }
        const list = query("#appearance-dependencies");
        list.replaceChildren(...[...dependencies].map(([id, references]) => {
            const item = document.createElement("li");
            item.textContent = `${presentation.assets[id]?.name ?? "Missing artwork"} (${id}) · ${references.join(", ")}`;
            return item;
        }));
        if (!dependencies.size) {
            const item = document.createElement("li");
            item.textContent = "This theme has no artwork dependencies.";
            list.append(item);
        }
    }
    const selectedStyle = selected && active ?
        (active.components[selected.visualStyle] ?? active.components[active.defaults[model.appearanceKind(selected.kind)]]) : undefined;
    const styleSelect = query("#appearance-style");
    styleSelect.replaceChildren(new Option("Theme default", ""), ...Object.entries(active?.components ?? {})
        .filter(([, style]) => selected && model.matchesAppearance(model.appearanceKind(selected.kind), style))
        .map(([id, style]) => new Option(style.name, id)));
    styleSelect.disabled = !selected || !active;
    query("#appearance-save-class").disabled = !selected || !active;
    styleSelect.value = selected?.visualStyle ?? "";
    const materialSelect = query("#appearance-material");
    const material = materialSelect.value;
    const materialIds = new Set(selectedStyle ? [
        ...Object.values(selectedStyle.layers), ...Object.values(selectedStyle.states).flatMap(Object.values),
        ...(selectedStyle.stack ?? []).map(layer => layer.material)
    ] : Object.keys(active?.materials ?? {}));
    materialSelect.replaceChildren(new Option("Choose a material", ""),
        ...[...materialIds].map(id => new Option(id, id)));
    materialSelect.value = materialIds.has(material) ? material : "";
    readMaterialFields();
    refreshLocalAppearance();
}

function materialOption(name) {
    return materialFields.elements.namedItem(name);
}

function updateSliceGuide() {
    const guide = query("#appearance-slice-guide");
    const asset = presentation.assets[materialOption("asset").value];
    const show = materialOption("slice-enable").checked && asset;
    guide.hidden = !show;
    if (!show) return;
    const bitmap = guide.querySelector("image");
    const image = new Image();
    image.onload = () => {
        if (presentation.assets[materialOption("asset").value] !== asset || guide.hidden) return;
        const width = image.naturalWidth, height = image.naturalHeight;
        const insets = materialOption("slice-insets").value.trim().split(/\s+/).map(Number);
        const [top, right, bottom, left] = insets.length === 4 && insets.every(Number.isFinite) ? insets : [0, 0, 0, 0];
        guide.setAttribute("viewBox", `0 0 ${width} ${height}`);
        bitmap.setAttribute("width", width);
        bitmap.setAttribute("height", height);
        bitmap.setAttribute("href", asset.data);
        guide.querySelector("path").setAttribute("d",
            `M${left} 0V${height} M${width - right} 0V${height} M0 ${top}H${width} M0 ${height - bottom}H${width}`);
    };
    image.src = asset.data;
}

function showAdvancedMaterial(material) {
    const gradient = material.gradient, slices = material.slices;
    materialOption("gradient-kind").value = gradient?.kind ?? "";
    materialOption("gradient-angle").value = gradient?.angle ?? 180;
    materialOption("gradient-center").value = gradient?.center.join(" ") ?? ".5 .5";
    materialOption("gradient-stops").value = gradient?.stops.map(stop =>
        `${stop.at} ${stop.color} ${stop.opacity}`).join("\n") ?? "";
    materialOption("slice-enable").checked = Boolean(slices);
    materialOption("slice-insets").value = slices?.insets.join(" ") ?? "8 8 8 8";
    materialOption("slice-minimum").value = slices?.minimum.join(" ") ?? "0 0";
    materialOption("slice-edges").value = slices?.edges ?? "stretch";
    materialOption("slice-center").value = slices?.center ?? "stretch";
    materialOption("slice-transparent").checked = Boolean(slices?.transparentCenter);
    const extras = Object.fromEntries(["corners", "borders", "bevel", "texture", "lighting", "finish"]
        .filter(name => material[name] !== undefined).map(name => [name, material[name]]));
    materialOption("material-extra").value = JSON.stringify(extras, null, 2);
    updateSliceGuide();
}

function readAdvancedMaterial() {
    const checklist = name => materialOption(name).value.trim().split(/\s+/).map(Number);
    const draft = JSON.parse(materialOption("material-extra").value || "{}");
    const keys = ["corners", "borders", "bevel", "texture", "lighting", "finish"];
    if (!draft || typeof draft !== "object" || Array.isArray(draft) || Object.keys(draft).some(key => !keys.includes(key)))
        throw new Error("Use the documented advanced material fields.");
    const result = Object.fromEntries(keys.map(key => [key, draft[key]]));
    if (materialOption("gradient-kind").value) {
        result.gradient = {kind: materialOption("gradient-kind").value, angle: materialOption("gradient-angle").valueAsNumber,
            center: checklist("gradient-center"), stops: materialOption("gradient-stops").value.trim().split(/\n/).filter(Boolean)
                .map(line => {
                    const [at, color, opacity = "1", extra] = line.trim().split(/\s+/);
                    if (extra !== undefined) throw new Error("A gradient stop uses position, color, and optional opacity.");
                    return {at: Number(at), color, opacity: Number(opacity)};
                })};
    }
    if (materialOption("slice-enable").checked) {
        result.slices = {insets: checklist("slice-insets"), minimum: checklist("slice-minimum"),
            edges: materialOption("slice-edges").value, center: materialOption("slice-center").value,
            transparentCenter: materialOption("slice-transparent").checked};
    }
    return {gradient: result.gradient, slices: result.slices, ...result};
}

for (const name of ["asset", "slice-enable", "slice-insets"])
    materialOption(name).addEventListener("input", updateSliceGuide);

function readMaterialFields() {
    const current = model.activeAppearanceTheme(presentation)?.materials[query("#appearance-material").value];
    materialFields.hidden = !current;
    if (!current) return;
    for (const name of ["fill", "end", "edge", "edgeWidth", "highlight", "radius", "opacity", "shape"])
        materialFields.elements.namedItem(name).value = current[name];
    for (const kind of ["shadow", "innerShadow", "glow"]) {
        for (const key of ["color", "sigma", "x", "y"])
            materialFields.elements.namedItem(kind + "-" + key).value = current[kind]?.[key] ?? "";
    }
    for (const name of ["asset", "mask"]) {
        const menu = materialFields.elements.namedItem(name);
        menu.replaceChildren(new Option("None", ""), ...Object.entries(presentation.assets).map(([id, asset]) => new Option(asset.name, id)));
        menu.value = current[name] ?? "";
    }
    const icons = model.activeAppearanceTheme(presentation).icons;
    const iconMenu = materialOption("icon");
    iconMenu.replaceChildren(new Option("None", ""), ...Object.entries(icons).map(([id, icon]) => new Option(icon.name, id)));
    iconMenu.value = current.icon ?? "";
    showAdvancedMaterial(current);
}

function placeAppearance(type, id, target, point) {
    if (type === "icon") {
        const material = query("#appearance-material").value;
        if (!material) throw new Error("Choose a material for the icon first.");
        const next = structuredClone(presentation);
        const theme = next.themes[next.activeTheme];
        (theme.materials ??= {})[material] = {...theme.materials?.[material], icon: id};
        setPresentation(model.readPresentation(next), true);
        return;
    }
    if (type === "asset" || type === "stock") {
        const stock = type === "stock" ? stockArtwork.get(id) : undefined;
        const asset = stock ? {name: stock.name, data: stock.artwork} :
            Object.hasOwn(presentation.assets, id) ? presentation.assets[id] : undefined;
        if (!asset) return;
        if (target && model.hasArtwork(target.kind)) {
            setControlArtwork(target, asset.data, model.hasCapArtwork(target.kind) ? target.artworkMode ?? "cap" : undefined,
                asset.name + " applied.");
        } else {
            placeNew({...starter("image"), label: asset.name, artwork: asset.data}, point, model.phoneSize("image"));
        }
        return;
    }
    const pack = model.activeAppearanceTheme(presentation);
    const style = pack?.components[id];
    if (!style || !Object.hasOwn(pack.components, id)) return;
    if (target) {
        if (!model.matchesAppearance(model.appearanceKind(target.kind), style)) throw new Error("Choose a compatible control.");
        const before = snapshot();
        target.visualStyle = id;
        record(before);
    } else {
        const kind = {panel: "rectangle", button: "toggle", dropdown: "choice", tab: "toggle", "icon-button": "action"}[style.kind] ?? style.kind;
        placeNew({...starter(kind), visualStyle: id}, point, model.phoneSize(kind));
    }
}

function setPresentation(next, previewOnly = false) {
    if (encoder.encode(model.serialize(controlsOnly(), theme, catalog, programs, next)).length > model.maxProjectBytes)
        throw new Error("The theme dependencies would take this layout over 2 MiB.");
    const before = snapshot();
    presentation = next;
    record(before, previewOnly);
}

const previewState = query("#appearance-state");
for (const state of model.appearanceStates) previewState.add(new Option(state, state));
previewState.onchange = () => refreshAppearance(true);
query("#appearance-compare").onclick = () => {
    const comparison = query("#appearance-comparison");
    if (!comparison.hidden) {
        comparison.hidden = true;
        for (const frame of comparison.querySelectorAll("iframe")) frame.removeAttribute("srcdoc");
        return;
    }
    const ids = Object.keys(presentation.themes);
    if (ids.length < 2) {
        status.textContent = "Load two themes to compare their appearance.";
        return;
    }
    const current = presentation.activeTheme || ids[0];
    const views = [current, ids.find(id => id !== current)];
    for (const [i, frame] of [...comparison.querySelectorAll("iframe")].entries()) {
        const id = views[i];
        frame.title = presentation.themes[id].name + " comparison preview";
        frame.srcdoc = runtime.html(controlsOnly(), theme,
            {catalog, programs, values: [...previewValues], generation: -1, state: previewState.value},
            {...presentation, activeTheme: id});
    }
    comparison.hidden = false;
};

themeSelection.onchange = () => applyArtwork(() => setPresentation({...presentation, activeTheme: themeSelection.value}, true));
query("#appearance-search").oninput = refreshAppearanceBrowser;
query("#appearance-icon-size").onchange = () => {
    libraryPreview = undefined;
    refreshAppearanceBrowser();
};
query("#appearance-library").ontoggle = refreshAppearanceBrowser;
query("#appearance-style").onchange = event => {
    if (!selected) return;
    const before = snapshot();
    if (event.target.value) selected.visualStyle = event.target.value;
    else delete selected.visualStyle;
    record(before, true);
};
query("#appearance-material").onchange = readMaterialFields;
materialFields.onsubmit = event => {
    event.preventDefault();
    applyArtwork(() => {
        const id = query("#appearance-material").value;
        if (!id) return;
        const next = structuredClone(presentation);
        const authored = next.themes[next.activeTheme];
        const current = model.activeAppearanceTheme(presentation).materials[id];
        const material = {...current};
        for (const name of ["fill", "end", "edge", "edgeWidth", "highlight", "radius", "opacity", "shape", "asset", "mask", "icon"]) {
            const field = materialFields.elements.namedItem(name);
            const value = field.type === "number" ? field.valueAsNumber : field.value;
            material[name] = value === "" ? undefined : value;
        }
        for (const kind of ["shadow", "innerShadow", "glow"]) {
            const color = materialFields.elements.namedItem(kind + "-color").value;
            const value = name => materialFields.elements.namedItem(kind + "-" + name).valueAsNumber;
            material[kind] = color ? {color, sigma: value("sigma") || 0, x: value("x") || 0, y: value("y") || 0} : undefined;
        }
        Object.assign(material, readAdvancedMaterial());
        const patch = {...authored.materials?.[id]};
        for (const [key, value] of Object.entries(material)) {
            if (JSON.stringify(value) !== JSON.stringify(current[key])) patch[key] = value ?? null;
        }
        (authored.materials ??= {})[id] = patch;
        setPresentation(model.readPresentation(next), true);
    });
};
bindFile(query("#appearance-import"), query("#appearance-pack-file"), async file => {
    if (file.size > model.maxProjectBytes) throw new Error("The theme pack exceeds 2 MiB.");
    const importVersion = layoutVersion;
    const next = model.readThemePack(await file.text(), presentation);
    if (importVersion === layoutVersion) setPresentation(next, true);
});
const packFolder = query("#appearance-pack-folder");
const packManifest = "cell-theme-pack.json";

async function readFolderPack(definition, getAsset, previous) {
    if (!definition || definition.size > model.maxProjectBytes)
        throw new Error("Choose a folder with a cell-theme-pack.json file at its root.");
    const manifestStamp = definition.lastModified + ":" + definition.size;
    const sameManifest = previous?.manifestStamp === manifestStamp;
    const text = sameManifest ? previous.text : await definition.text();
    const paths = sameManifest ? previous.paths : model.packAssetPaths(text);
    let bytes = definition.size;
    const found = new Map(), stamps = new Map();
    for (const path of paths) {
        const file = await getAsset(path);
        if (!file) throw new Error("Missing relative asset " + path);
        bytes += file.size;
        if (bytes > model.maxProjectBytes) throw new Error("The pack and its assets exceed 2 MiB.");
        found.set(path, file);
        stamps.set(path, file.lastModified + ":" + file.size);
    }
    if (sameManifest && [...stamps].every(([path, stamp]) => previous.stamps.get(path) === stamp)) return undefined;
    const files = new Map();
    for (const [path, file] of found) {
        const artwork = previous?.stamps.get(path) === stamps.get(path)
            ? previous.files.get(path) : await readArtwork(file, true);
        files.set(path, artwork);
    }
    return {text, files, paths, manifestStamp, stamps};
}

query("#appearance-import-folder").onclick = () => packFolder.click();
packFolder.onchange = async () => {
    const version = layoutVersion;
    try {
        const selectedFiles = [...packFolder.files];
        if (!selectedFiles.length) return;
        if (selectedFiles.length > 1024) throw new Error("The pack folder contains too many files.");
        const byPath = new Map(selectedFiles.map(file => [file.webkitRelativePath.split("/").slice(1).join("/"), file]));
        const {text, files} = await readFolderPack(byPath.get(packManifest), path => byPath.get(path));
        if (version === layoutVersion) {
            setPresentation(model.readThemePack(text, presentation, files), true);
            status.textContent = "Theme pack folder imported.";
        }
    } catch (error) {
        status.textContent = error.message;
    } finally {
        packFolder.value = "";
    }
};
const watchButton = query("#appearance-watch");
const watchFolderButton = query("#appearance-watch-folder");
let watchedPack;
watchButton.disabled = typeof window.showOpenFilePicker !== "function";
watchFolderButton.disabled = typeof window.showDirectoryPicker !== "function";

function stopWatchingPack() {
    if (!watchedPack) return;
    clearInterval(watchedPack.timer);
    watchedPack.button.textContent = watchedPack.label;
    watchedPack.button.setAttribute("aria-pressed", "false");
    watchedPack = undefined;
}

async function folderAsset(root, path) {
    const parts = path.split("/");
    const filename = parts.pop();
    try {
        let directory = root;
        for (const part of parts) directory = await directory.getDirectoryHandle(part);
        return await (await directory.getFileHandle(filename)).getFile();
    } catch (error) {
        if (error.name !== "NotFoundError") throw error;
    }
}

function updateWatchedPack(watcher, text, files) {
    const previous = presentation;
    const active = previous.activeTheme;
    const remaining = Object.entries(previous.themes).filter(([id]) => !watcher.themes.has(id));
    const usedAssets = new Set([theme.backgroundAsset, ...controls.map(control => control.assetId),
        ...(previous.previewAssets ?? []).filter(id => !watcher.previews.has(id))]);
    const usedIcons = new Set();
    for (const [, theme] of remaining) {
        for (const material of Object.values(theme.materials ?? {})) {
            for (const id of [material?.asset, material?.mask, material?.texture?.asset]) usedAssets.add(id);
            usedIcons.add(material?.icon);
        }
    }
    const replace = {themes: watcher.themes, previews: watcher.previews,
        assets: new Set([...watcher.assets].filter(id => !usedAssets.has(id))),
        icons: new Set([...watcher.icons].filter(id => !usedIcons.has(id)))};
    const next = model.readThemePack(text, previous, files, replace);
    const owned = {};
    for (const domain of ["themes", "assets", "icons"])
        owned[domain] = new Set(Object.keys(next[domain]).filter(id => replace[domain].has(id) || !Object.hasOwn(previous[domain], id)));
    owned.previews = new Set((next.previewAssets ?? []).filter(id =>
        replace.previews.has(id) || !previous.previewAssets?.includes(id)));
    if (!watcher.themes.size || watcher.themes.has(active))
        next.activeTheme = owned.themes.has(active) ? active : [...owned.themes][0];
    setPresentation(next, true);
    Object.assign(watcher, owned);
}

async function watchTheme(button, pick) {
    const wasWatching = watchedPack?.button === button;
    stopWatchingPack();
    if (wasWatching) return;
    const version = layoutVersion;
    try {
        const handle = await pick();
        if (!handle || version !== layoutVersion) return;
        const watcher = watchedPack = {button, label: button.textContent, version, busy: false,
            themes: new Set(), assets: new Set(), icons: new Set(), previews: new Set()};
        button.textContent = "Stop watching";
        button.setAttribute("aria-pressed", "true");
        const refresh = async () => {
            if (watcher !== watchedPack || watcher.busy || document.hidden) return;
            if (watcher.version !== layoutVersion) {
                stopWatchingPack();
                return;
            }
            watcher.busy = true;
            try {
                const directory = handle.kind === "directory";
                const file = directory ? await folderAsset(handle, packManifest) : await handle.getFile();
                const pack = await readFolderPack(file, directory ? path => folderAsset(handle, path) : () => undefined,
                    watcher.source);
                if (watchedPack !== watcher || layoutVersion !== watcher.version) return;
                if (!pack) return;
                updateWatchedPack(watcher, pack.text, pack.files);
                watcher.source = pack;
                status.textContent = "Watching " + handle.name + ".";
            } catch (error) {
                if (watchedPack === watcher) status.textContent = error.message;
            } finally {
                watcher.busy = false;
            }
        };
        watcher.timer = setInterval(refresh, 1000);
        await refresh();
    } catch (error) {
        if (error.name !== "AbortError") status.textContent = error.message;
    }
}

watchButton.onclick = () => watchTheme(watchButton, async () => {
    const [handle] = await window.showOpenFilePicker({multiple: false,
        types: [{description: "Cell theme pack", accept: {"application/json": [".json"]}}]});
    return handle;
});
watchFolderButton.onclick = () => watchTheme(watchFolderButton, () => window.showDirectoryPicker({mode: "read"}));

bindFile(query("#appearance-asset"), query("#appearance-asset-file"), async file => {
    const importVersion = layoutVersion;
    const data = await readArtwork(file, true);
    if (importVersion !== layoutVersion) return;
    const assets = {...presentation.assets};
    model.registerAsset(assets, data, file.name);
    setPresentation(model.readPresentation({...presentation, assets}));
});
query("#appearance-export").onclick = () => applyArtwork(() =>
    download(model.writeThemePack(presentation), "application/json", "cell-theme-pack.json"));
query("#appearance-native").onclick = async () => {
    const button = query("#appearance-native");
    button.disabled = true;
    try {
        const name = presentation.activeTheme;
        const layout = grid === phoneGrid ? "portrait" : "wide";
        const scene = await model.nativeScene(controlsOnly(), theme, presentation,
            {phone: grid === phoneGrid, catalog, values: [...previewValues], visualState: query("#appearance-state").value}, async data => {
                const image = new Image();
                image.src = data;
                await image.decode();
                const scale = Math.min(1, 768 / Math.max(image.naturalWidth, image.naturalHeight));
                const bitmap = document.createElement("canvas");
                bitmap.width = Math.max(1, Math.round(image.naturalWidth * scale));
                bitmap.height = Math.max(1, Math.round(image.naturalHeight * scale));
                bitmap.getContext("2d").drawImage(image, 0, 0, bitmap.width, bitmap.height);
                return {png: bitmap.toDataURL("image/png").split(",")[1],
                    sourceScale: [bitmap.width / image.naturalWidth, bitmap.height / image.naturalHeight]};
            });
        download(scene, "application/json", `cell-${name}-${layout}.cellskin.json`);
        status.textContent = "Run cell_skin_preview to render this scene through the native Canvas.";
    } catch (error) {
        status.textContent = error.message;
    } finally {
        button.disabled = !presentation.activeTheme;
    }
};
query("#appearance-demo").onclick = () => {
    const looks = model.readThemePack(JSON.stringify(CellDesignerThemeExamples));
    const gain = {key: "gain", name: "Gain", value: .62, minimum: 0, maximum: 1, step: .01, choices: []};
    const demo = [
        {kind: "rectangle", label: "Backplate", x: 0, y: 0, width: 12, height: 6},
        {kind: "knob", label: "Drive", key: "gain", x: 0, y: 0, width: 4, height: 4, showGainReduction: true},
        {kind: "fader", label: "Level", key: "gain", x: 4, y: 0, width: 3, height: 5},
        {kind: "meter", label: "Output", key: "output-peak", x: 7, y: 0, width: 5, height: 1},
        {kind: "slider", label: "Mix", key: "gain", x: 0, y: 4, width: 4, height: 1},
        {kind: "choice", label: "Mode", key: "mode", x: 7, y: 1, width: 5, height: 1},
        {kind: "rectangle", label: "Response", visualStyle: "analysis", x: 7, y: 2, width: 5, height: 3},
        {kind: "toggle", label: "Active", key: "bypass", x: 0, y: 5, width: 4, height: 1},
        {kind: "toggle", label: "Alternate", key: "bypass", visualStyle: "tab", x: 4, y: 5, width: 4, height: 1},
        {kind: "action", label: "Reset", action: "reset", visualStyle: "icon-button", x: 8, y: 5, width: 4, height: 1}
    ];
    const parameters = [gain, {key: "mode", name: "Mode", value: 1, minimum: 0, maximum: 2, step: 1, choices: ["Clean", "Warm", "Hot"]},
        {key: "bypass", name: "Bypass", value: 0, minimum: 0, maximum: 1, step: 1, choices: ["On", "Off"]}]
        .map(parameter => ({unit: "", readonly: false, ...parameter}));
    loadShowcase(demo, model.defaultTheme, parameters, [1], "Theme comparison loaded.", looks);
};

query("#export-live").onclick = () => applyArtwork(() =>
    download(liveContent(), "text/html", "cell-designer-live.html"));

function exportEditor(bindings) {
    if (!controls.length && (bindings || !theme.backgroundArtwork)) {
        status.textContent = bindings ? "Add a control before exporting bindings." : "Add a control or background image before exporting.";
        return;
    }
    if (model.parameterKeys(controls).length > 128) {
        status.textContent = "Reduce the layout to 128 distinct parameter bindings before exporting.";
        return;
    }
    if (model.actionBindings(controls).length > 128) {
        status.textContent = "Reduce the layout to 128 action bindings before exporting.";
        return;
    }
    const layout = controlsOnly();
    if (bindings) download(model.cppBindings(layout), "text/plain", "cell-ui-bindings.hpp");
    else download(CellDesignerRuntime.html(layout, theme, undefined, presentation), "text/html", "cell-plugin-editor.html");
    const issues = exportIssues();
    status.textContent = (bindings ? "C++ bindings exported." : "WebView HTML exported.") +
        (issues.length ? " " + issues.join(". ") + "." : "");
}
query("#export").onclick = () => exportEditor(false);
query("#export-cpp").onclick = () => exportEditor(true);
window.addEventListener("beforeunload", event => {
    if (documentText() === saved) return;
    event.preventDefault();
    event.returnValue = true;
});

try {
    for (const data of JSON.parse(localStorage.getItem(componentStorage) ?? "[]").slice(0, 32)) {
        const component = model.readComponent(JSON.stringify(data));
        components.set(component.name, component);
    }
} catch { /* An unavailable library does not prevent editing a layout. */ }
refreshComponents();
select([]);
refreshProject();
