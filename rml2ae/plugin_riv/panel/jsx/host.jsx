// Rive Player Live: bridge between the panel and the Rive Player effect. ExtendScript (ES3). Never opens a dialog:
// every entry point returns a string, "ERR:..." on failure.
var RVL = RVL || {};
RVL.MATCH = "RIVE RivePlayer";
RVL.esc = function (s) { return String(s).replace(/\\/g, "\\\\").replace(/"/g, "\\\""); };
RVL.find = function () {
    var comp = app.project ? app.project.activeItem : null;
    if (!(comp && comp instanceof CompItem)) return null;
    var pick = function (layers) {
        for (var i = 0; i < layers.length; i++) {
            var fxs = layers[i].property("ADBE Effect Parade");
            if (!fxs) continue;
            for (var k = 1; k <= fxs.numProperties; k++) if (fxs.property(k).matchName === RVL.MATCH) return { comp: comp, layer: layers[i], fx: fxs.property(k) };
        }
        return null;
    };
    var hit = pick(comp.selectedLayers);
    if (hit) return hit;
    var all = [];
    for (var j = 1; j <= comp.numLayers; j++) all.push(comp.layer(j));
    return pick(all);
};
// The view model slots are the effect's last 22 valued parameters: 12 numbers, 6 booleans, 4 colours.
RVL.slots = function (fx) {
    var v = [];
    for (var i = 1; i <= fx.numProperties; i++) {
        var p = fx.property(i);
        var t = p.propertyValueType;
        if (t === PropertyValueType.OneD || t === PropertyValueType.COLOR) v.push(p);
    }
    if (v.length < 22) return null;
    v = v.slice(v.length - 22);
    return { n: v.slice(0, 12), b: v.slice(12, 18), c: v.slice(18, 22) };
};
RVL.sourcePath = function (id) {
    var f = new File(Folder.userData.fsName + "/RivePlayer/sources.tsv");
    if (!f.exists) f = new File("~/Library/Application Support/RivePlayer/sources.tsv");
    if (!f.exists || !f.open("r")) return "";
    f.encoding = "UTF-8";
    var path = "";
    while (!f.eof) {
        var line = f.readln();
        var tab = line.indexOf("\t");
        if (tab > 0 && parseInt(line.substring(0, tab), 10) === id) path = line.substring(tab + 1);
    }
    f.close();
    return path;
};
function rvlRead() {
    try {
        var hit = RVL.find();
        if (!hit) return "ERR:No layer with the Rive Player effect in the active composition";
        var s = RVL.slots(hit.fx);
        if (!s) return "ERR:Unexpected Rive Player parameters";
        var id = Math.round(hit.fx.property(1).value);
        var out = '{"layer":"' + RVL.esc(hit.layer.name) + '","time":' + hit.comp.time + ',"path":"' + RVL.esc(RVL.sourcePath(id)) + '"';
        var artboard = 0;
        try { artboard = Math.round(hit.fx.property("Artboard").value); } catch (e1) {}
        out += ',"artboard":' + artboard + ',"n":[';
        var i;
        for (i = 0; i < 12; i++) out += (i ? "," : "") + s.n[i].value;
        out += '],"b":[';
        for (i = 0; i < 6; i++) out += (i ? "," : "") + (s.b[i].value ? 1 : 0);
        out += '],"c":[';
        for (i = 0; i < 4; i++) { var c = s.c[i].value; out += (i ? "," : "") + "[" + c[0] + "," + c[1] + "," + c[2] + "," + c[3] + "]"; }
        return out + "]}";
    } catch (e) { return "ERR:" + e.toString(); }
}
// n, b, c: comma-separated values ("" keeps a slot as it is; colours as r/g/b/a 0..1). keys: 1 = keyframe at the
// current time, 0 = plain value unless the parameter already has keyframes.
function rvlWrite(n, b, c, keys) {
    try {
        var hit = RVL.find();
        if (!hit) return "ERR:No layer with the Rive Player effect in the active composition";
        var s = RVL.slots(hit.fx);
        if (!s) return "ERR:Unexpected Rive Player parameters";
        var t = hit.comp.time, count = 0;
        var put = function (p, v) {
            if (keys || p.numKeys > 0) p.setValueAtTime(t, v); else p.setValue(v);
            count++;
        };
        app.beginUndoGroup("Rive Player Live: send values");
        try {
            var i, a = String(n).split(",");
            for (i = 0; i < 12 && i < a.length; i++) if (a[i] !== "") put(s.n[i], parseFloat(a[i]));
            a = String(b).split(",");
            for (i = 0; i < 6 && i < a.length; i++) if (a[i] !== "") put(s.b[i], a[i] === "1" ? 1 : 0);
            a = String(c).split(",");
            for (i = 0; i < 4 && i < a.length; i++) if (a[i] !== "") { var q = a[i].split("/"); put(s.c[i], [parseFloat(q[0]), parseFloat(q[1]), parseFloat(q[2]), parseFloat(q[3])]); }
        } finally { app.endUndoGroup(); }
        return "OK:" + count + " on " + hit.layer.name;
    } catch (e) { return "ERR:" + e.toString(); }
}
// Opens the native preview window (rv_live, installed beside the plugin's log). It exits by itself if one is open.
function rvlLaunch() {
    try {
        var f = new File(Folder.userData.fsName + "/RivePlayer/rv_live");
        if (!f.exists) return "ERR:The preview window is not installed (rv_live)";
        system.callSystem('"' + f.fsName + '" > /dev/null 2>&1 &');
        return "OK";
    } catch (e) { return "ERR:" + e.toString(); }
}
