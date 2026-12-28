package io.github.p4aurecomp;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.DashPathEffect;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.os.Bundle;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * Touch layout editor for P4AU. Every piece can be moved on its own (the d-pad moves as one), resized with its
 * corner handle or the -/+ buttons, deleted, and new buttons or macros (one button pressing several, like A+B) can be
 * added. The layout is written to config.txt as NX_TOUCH_LAYOUT=v2;ID:x,y,r,mask,label;... (read by
 * runtime/src/touch_layout.cpp); the style picked in the launcher (NX_TOUCH_STYLE) is previewed here.
 *
 * The preview keeps the screen's aspect ratio so the 0..1 fractions mean the same as in the game. The help strip,
 * the selection bar and the bottom buttons live outside the preview, so they never cover or steal touches from the
 * controls being edited.
 */
public class ControlsEditor extends Activity {
    // Glyphs of kFont in tools/shaders/present/overlay.glsl (5 bits each, up to six per label).
    static final int G_NONE = 0, G_A = 1, G_B = 2, G_X = 3, G_Y = 4, G_L = 5, G_R = 6, G_Z = 7, G_PLUS = 8,
            G_MINUS = 9, G_UP = 10, G_DOWN = 11, G_LEFT = 12, G_RIGHT = 13, G_3 = 14, G_D0 = 15, G_O = 25,
            G_M = 26, G_C = 27, G_U = 28, G_S = 29, G_T = 30;

    // NpadButton bits (runtime/src/platform.h).
    static final long B_A = 1L << 0, B_B = 1L << 1, B_X = 1L << 2, B_Y = 1L << 3, B_STICK_L = 1L << 4,
            B_STICK_R = 1L << 5, B_L = 1L << 6, B_R = 1L << 7, B_ZL = 1L << 8, B_ZR = 1L << 9, B_PLUS = 1L << 10,
            B_MINUS = 1L << 11, B_LEFT = 1L << 12, B_UP = 1L << 13, B_RIGHT = 1L << 14, B_DOWN = 1L << 15;

    static final int SHAPE_BUTTON = 1, SHAPE_WIDE = 2, SHAPE_SMALL = 3, SHAPE_DPAD = 4;
    static final float MIN_BUTTON_R = 0.022f, MAX_BUTTON_R = 0.26f;
    static final float MIN_STICK_R = 0.06f, MAX_STICK_R = 0.20f;

    static final int BG = Color.rgb(16, 14, 4);
    static final int ACCENT = Color.rgb(255, 205, 0);
    static final int INK = Color.rgb(20, 20, 24);

    static final class Piece {
        String id;       // default name (A, B, ..., STICK, L3, R3) or C1, C2... for added pieces
        float x, y, r;   // 0..1 across the screen, r: fraction of the height (base radius; NX_TOUCH_SIZE scales buttons)
        long mask;       // buttons it presses (0 for the stick)
        long label;      // packed glyphs (touch_label)
        String group;    // "dpad" for the four arrow pieces, null otherwise
        boolean stick;
    }

    static final class BtnDef {
        final String name;
        final long mask, full, brief;
        final int nFull, nBrief;
        BtnDef(String name, long mask, long full, long brief) {
            this.name = name;
            this.mask = mask;
            this.full = full;
            this.brief = brief;
            this.nFull = glyphCount(full);
            this.nBrief = glyphCount(brief);
        }
    }

    static long glyphs(int... gs) {
        long l = 0;
        for (int i = 0; i < gs.length && i < 6; i++) l |= ((long) gs[i]) << (5 * i);
        return l;
    }

    static int glyphCount(long label) {
        int n = 0;
        for (int i = 0; i < 6; i++) if (((label >> (5 * i)) & 31L) != 0) n = i + 1;
        return n;
    }

    // Order matches label_for_mask() in touch_layout.cpp (macros labelled A+B, A+B+C, ...).
    static final BtnDef[] CATALOG = {
            new BtnDef("A", B_A, glyphs(G_A), glyphs(G_A)),
            new BtnDef("B", B_B, glyphs(G_B), glyphs(G_B)),
            new BtnDef("X", B_X, glyphs(G_X), glyphs(G_X)),
            new BtnDef("Y", B_Y, glyphs(G_Y), glyphs(G_Y)),
            new BtnDef("L", B_L, glyphs(G_L), glyphs(G_L)),
            new BtnDef("R", B_R, glyphs(G_R), glyphs(G_R)),
            new BtnDef("ZL", B_ZL, glyphs(G_Z, G_L), glyphs(G_Z, G_L)),
            new BtnDef("ZR", B_ZR, glyphs(G_Z, G_R), glyphs(G_Z, G_R)),
            new BtnDef("+", B_PLUS, glyphs(G_PLUS), glyphs(G_PLUS)),
            new BtnDef("−", B_MINUS, glyphs(G_MINUS), glyphs(G_MINUS)),
            new BtnDef("▲", B_UP, glyphs(G_UP), glyphs(G_UP)),
            new BtnDef("▼", B_DOWN, glyphs(G_DOWN), glyphs(G_DOWN)),
            new BtnDef("◀", B_LEFT, glyphs(G_LEFT), glyphs(G_LEFT)),
            new BtnDef("▶", B_RIGHT, glyphs(G_RIGHT), glyphs(G_RIGHT)),
            new BtnDef("OMC", B_STICK_L, glyphs(G_O, G_M, G_C), glyphs(G_L, G_3)),
            new BtnDef("BURST", B_STICK_R, glyphs(G_B, G_U, G_R, G_S, G_T), glyphs(G_R, G_3)),
    };

    static final String[] GLYPH_TEXT = {"", "A", "B", "X", "Y", "L", "R", "Z", "+", "−", "▲", "▼", "◀", "▶", "3",
            "0", "1", "2", "3", "4", "5", "6", "7", "8", "9", "O", "M", "C", "U", "S", "T"};

    static String labelString(long label) {
        StringBuilder s = new StringBuilder();
        for (int i = 0; i < 6; i++) {
            int g = (int) ((label >> (5 * i)) & 31L);
            if (g <= 0 || g >= GLYPH_TEXT.length) continue;
            s.append(GLYPH_TEXT[g]);
        }
        return s.toString();
    }

    static long labelForMask(long mask) {
        List<BtnDef> on = new ArrayList<>();
        for (BtnDef d : CATALOG) if ((mask & d.mask) != 0) on.add(d);
        if (on.isEmpty()) return 0;
        if (on.size() == 1) return on.get(0).full;
        int totalFull = on.size() - 1;
        int totalBrief = on.size() - 1;
        for (BtnDef d : on) {
            totalFull += d.nFull;
            totalBrief += d.nBrief;
        }
        boolean brief = false;
        if (totalFull > 6) {
            if (totalBrief <= 6) brief = true;
        }
        List<Integer> gs = new ArrayList<>();
        boolean sep = totalFull <= 6 || (brief && totalBrief <= 6);
        for (int k = 0; k < on.size(); k++) {
            BtnDef d = on.get(k);
            if (sep && k > 0) gs.add(G_PLUS);
            long g = brief ? d.brief : d.full;
            for (int i = 0; i < 6; i++) {
                int c = (int) ((g >> (5 * i)) & 31L);
                if (c != 0) gs.add(c);
            }
        }
        long out = 0;
        for (int i = 0; i < gs.size() && i < 6; i++) out |= ((long) gs.get(i)) << (5 * i);
        return out;
    }

    static boolean isDpadId(String id) {
        return "UP".equals(id) || "DOWN".equals(id) || "LEFT".equals(id) || "RIGHT".equals(id);
    }

    static int shapeOf(Piece p) {
        if (isDpadId(p.id)) return SHAPE_DPAD;
        if (p.mask == B_MINUS || p.mask == B_PLUS) return SHAPE_SMALL;
        if (p.mask == B_STICK_L || p.mask == B_STICK_R) return SHAPE_WIDE;
        if ((p.mask & (p.mask - 1)) != 0) return SHAPE_WIDE;
        return SHAPE_BUTTON;
    }

    final boolean es = Locale.getDefault().getLanguage().equals("es");
    float sizeScale = 1f;
    String style = "crt";
    boolean mirrored = false;
    final List<Piece> pieces = new ArrayList<>();
    int customAdded = 0;

    EditorView view;
    TextView selTitle, selSize;
    Button sizeDown, sizeUp, macroBtn, deleteBtn;
    LinearLayout padDirs;
    final String[] PAD_IDS = {"UP", "DOWN", "LEFT", "RIGHT"};
    final String[] PAD_LABELS = {"▲", "▼", "◀", "▶"};

    String t(String spanish, String english) { return es ? spanish : english; }

    File configFile() { return new File(Launcher.dataDir(), "config.txt"); }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        Map<String, String> config = Launcher.readConfig(configFile());
        try {
            sizeScale = Math.max(50, Math.min(160, Integer.parseInt(config.get("NX_TOUCH_SIZE")))) / 100f;
        } catch (Exception ignored) {
        }
        style = config.get("NX_TOUCH_STYLE");
        if (style == null || style.isEmpty()) style = "crt";
        if (!"classic".equals(style) && !"crt".equals(style) && !"sumi".equals(style) && !"glitch".equals(style))
            style = "crt";
        mirrored = "1".equals(config.get("NX_TOUCH_MIRROR"));
        loadLayout(config.get("NX_TOUCH_LAYOUT"));

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(BG);
        root.setPadding(dp(8), dp(4), dp(8), dp(4));

        // Compact help strip: fixed px size (dp) so a huge system font scale cannot cover the controls.
        TextView help = new TextView(this);
        help.setText(t("Arrastra cada pieza (cruceta entera). Tirador: tamaño (en la cruceta, toda la caja); −/+: pieza o dirección elegida. Añade, borra o crea macros (A+B). Rojo: choque.",
                "Drag each piece (the d-pad as one). Handle: size (on the d-pad, its whole box); −/+: selected piece or direction. Add, delete or make macros (A+B). Red: overlap."));
        help.setTextColor(Color.rgb(220, 220, 230));
        help.setTextSize(TypedValue.COMPLEX_UNIT_PX, dp(11f));
        help.setGravity(Gravity.CENTER);
        help.setMaxLines(2);
        help.setLineSpacing(0f, 1.05f);
        help.setPadding(dp(4), dp(1), dp(4), dp(3));
        root.addView(help, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT));

        view = new EditorView(this);
        root.addView(view, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));

        // Selection bar: fixed height, so showing the selected piece's actions never resizes the preview mid-drag.
        HorizontalScrollView selScroll = new HorizontalScrollView(this);
        selScroll.setHorizontalScrollBarEnabled(false);
        LinearLayout selBar = new LinearLayout(this);
        selBar.setOrientation(LinearLayout.HORIZONTAL);
        selBar.setGravity(Gravity.CENTER_VERTICAL);
        selBar.setBackgroundColor(Color.rgb(26, 25, 20));
        selBar.setPadding(dp(6), dp(2), dp(6), dp(2));
        selTitle = labelView("", 12.5f, ACCENT);
        selTitle.setTypeface(Typeface.DEFAULT_BOLD);
        selTitle.setSingleLine(true);
        selTitle.setPadding(dp(2), 0, dp(8), 0);
        selBar.addView(selTitle, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));
        padDirs = new LinearLayout(this);
        padDirs.setOrientation(LinearLayout.HORIZONTAL);
        padDirs.setGravity(Gravity.CENTER_VERTICAL);
        padDirs.setVisibility(View.GONE);
        for (int i = 0; i < PAD_IDS.length; i++) {
            final String id = PAD_IDS[i];
            Button b = smallButton(PAD_LABELS[i], Color.rgb(52, 52, 66), Color.WHITE);
            b.setTextSize(TypedValue.COMPLEX_UNIT_PX, dp(11f));
            b.setPadding(dp(7), dp(5), dp(7), dp(5));
            b.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View v) {
                    for (Piece q : pieces) if (q.id.equals(id)) {
                        view.selectedId = id;
                        view.invalidate();
                        updateSelectionBar();
                        return;
                    }
                }
            });
            padDirs.addView(b, marginLp(dp(1), dp(2), dp(1), dp(2)));
        }
        selBar.addView(padDirs, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));
        sizeDown = smallButton("−", Color.rgb(62, 62, 76), Color.WHITE);
        selBar.addView(sizeDown, marginLp(dp(2), dp(2), dp(2), dp(2)));
        selSize = labelView("", 12, Color.rgb(235, 235, 245));
        selSize.setGravity(Gravity.CENTER);
        selSize.setSingleLine(true);
        selSize.setPadding(dp(4), 0, dp(4), 0);
        selBar.addView(selSize, new LinearLayout.LayoutParams(dp(52), ViewGroup.LayoutParams.WRAP_CONTENT));
        sizeUp = smallButton("+", Color.rgb(62, 62, 76), Color.WHITE);
        selBar.addView(sizeUp, marginLp(dp(2), dp(2), dp(6), dp(2)));
        macroBtn = smallButton(t("Botones…", "Buttons…"), Color.rgb(62, 62, 76), Color.WHITE);
        selBar.addView(macroBtn, marginLp(dp(2), dp(2), dp(2), dp(2)));
        deleteBtn = smallButton(t("Eliminar", "Delete"), Color.rgb(112, 38, 38), Color.WHITE);
        selBar.addView(deleteBtn, marginLp(dp(2), dp(2), dp(2), dp(2)));
        selScroll.addView(selBar, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));
        root.addView(selScroll, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(40)));

        LinearLayout bar = new LinearLayout(this);
        bar.setGravity(Gravity.CENTER);
        bar.setPadding(0, dp(4), 0, dp(2));
        Button add = smallButton(t("+ Botón", "+ Button"), ACCENT, INK);
        Button restore = smallButton(t("Restablecer", "Reset"), Color.rgb(62, 62, 76), Color.WHITE);
        Button cancel = smallButton(t("Cancelar", "Cancel"), Color.rgb(62, 62, 76), Color.WHITE);
        Button save = smallButton(t("Guardar", "Save"), ACCENT, INK);
        add.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { openButtonDialog(null); }
        });
        restore.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                loadDefaults();
                view.selectedId = null;
                view.invalidate();
                updateSelectionBar();
            }
        });
        cancel.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { finish(); }
        });
        save.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { saveLayout(); }
        });
        for (Button b : new Button[] {add, restore, cancel, save}) {
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            lp.leftMargin = dp(3);
            lp.rightMargin = dp(3);
            bar.addView(b, lp);
        }
        root.addView(bar, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT,
                LinearLayout.LayoutParams.WRAP_CONTENT));

        sizeDown.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { view.scaleSelectedPiece(1f / 1.12f); updateSelectionBar(); }
        });
        sizeUp.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { view.scaleSelectedPiece(1.12f); updateSelectionBar(); }
        });
        macroBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                Piece p = view.selectedPiece();
                if (p != null && !p.stick && p.group == null) openButtonDialog(p);
            }
        });
        deleteBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                Piece p = view.selectedPiece();
                if (p == null || p.stick) return;
                List<Piece> sel = view.selectedGroupPieces();
                pieces.removeAll(sel);
                view.selectedId = null;
                view.invalidate();
                updateSelectionBar();
            }
        });

        setContentView(root);
        hideSystemBars();
        updateSelectionBar();
    }

    @Override
    public void onWindowFocusChanged(boolean focus) {
        super.onWindowFocusChanged(focus);
        if (focus) hideSystemBars();
    }

    void hideSystemBars() {  // as the game does (runtime/src/platform_android.cpp: 0x1706)
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                | View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_FULLSCREEN);
    }

    TextView labelView(String text, float sizePx, int color) {
        TextView v = new TextView(this);
        v.setText(text);
        v.setTextColor(color);
        v.setTextSize(TypedValue.COMPLEX_UNIT_PX, dp(sizePx));
        v.setIncludeFontPadding(false);
        return v;
    }

    LinearLayout.LayoutParams marginLp(int l, int t, int r, int b) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.setMargins(l, t, r, b);
        return lp;
    }

    Button smallButton(String text, int color, int textColor) {
        Button b = new Button(this);
        b.setText(text);
        b.setAllCaps(false);
        b.setTextColor(textColor);
        b.setBackgroundColor(color);
        b.setTextSize(TypedValue.COMPLEX_UNIT_PX, dp(11.5f));
        b.setTypeface(Typeface.DEFAULT_BOLD);
        b.setMinWidth(0);
        b.setMinimumWidth(0);
        b.setMinHeight(0);
        b.setMinimumHeight(0);
        b.setIncludeFontPadding(false);
        b.setPadding(dp(10), dp(5), dp(10), dp(5));
        b.setStateListAnimator(null);
        return b;
    }

    int dp(float v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    float displayRadius(Piece p) { return p.stick ? p.r : p.r * sizeScale; }

    static float clampF(float v, float lo, float hi) { return Math.max(lo, Math.min(hi, v)); }

    Piece makePiece(String id, float x, float y, float r, long mask, long label, String group, boolean stick) {
        Piece p = new Piece();
        p.id = id;
        p.x = x;
        p.y = y;
        p.r = r;
        p.mask = mask;
        p.label = label;
        p.group = group;
        p.stick = stick;
        return p;
    }

    void addDefault(String id, float x, float y, float r, long mask, long label, String group, boolean stick) {
        pieces.add(makePiece(id, x, y, r, mask, label, group, stick));
    }

    // The default P4AU layout (runtime/src/touch_layout.cpp kP4AU + STICK); the four arrows share the d-pad group.
    void loadDefaults() {
        pieces.clear();
        customAdded = 0;
        addDefault("A", 0.950f, 0.80f, 0.070f, B_A, glyphs(G_A), null, false);
        addDefault("B", 0.855f, 0.80f, 0.070f, B_B, glyphs(G_B), null, false);
        addDefault("X", 0.925f, 0.58f, 0.070f, B_X, glyphs(G_X), null, false);
        addDefault("Y", 0.830f, 0.58f, 0.070f, B_Y, glyphs(G_Y), null, false);
        addDefault("R", 0.735f, 0.58f, 0.060f, B_R, glyphs(G_R), null, false);
        addDefault("ZR", 0.760f, 0.80f, 0.060f, B_ZR, glyphs(G_Z, G_R), null, false);
        addDefault("L", 0.055f, 0.08f, 0.052f, B_L, glyphs(G_L), null, false);
        addDefault("ZL", 0.055f, 0.24f, 0.052f, B_ZL, glyphs(G_Z, G_L), null, false);
        addDefault("MINUS", 0.440f, 0.07f, 0.045f, B_MINUS, glyphs(G_MINUS), null, false);
        addDefault("PLUS", 0.560f, 0.07f, 0.045f, B_PLUS, glyphs(G_PLUS), null, false);
        addDefault("UP", 0.135f, 0.31f, 0.048f, B_UP, glyphs(G_UP), "dpad", false);
        addDefault("DOWN", 0.135f, 0.49f, 0.048f, B_DOWN, glyphs(G_DOWN), "dpad", false);
        addDefault("LEFT", 0.085f, 0.40f, 0.048f, B_LEFT, glyphs(G_LEFT), "dpad", false);
        addDefault("RIGHT", 0.185f, 0.40f, 0.048f, B_RIGHT, glyphs(G_RIGHT), "dpad", false);
        addDefault("STICK", 0.150f, 0.76f, 0.120f, 0, 0, null, true);
        addDefault("L3", 0.645f, 0.58f, 0.052f, B_STICK_L, glyphs(G_O, G_M, G_C), null, false);
        addDefault("R3", 0.670f, 0.80f, 0.052f, B_STICK_R, glyphs(G_B, G_U, G_R, G_S, G_T), null, false);
        if (mirrored) {
            for (Piece p : pieces) if (p.stick) p.x = 1f - p.x;
        }
    }

    static long parseLongAuto(String s) {
        s = s.trim();
        if (s.startsWith("0x") || s.startsWith("0X")) return Long.parseLong(s.substring(2), 16);
        return Long.parseLong(s, 10);
    }

    void ensureStick() {
        for (Piece p : pieces) if (p.stick) return;
        pieces.add(makePiece("STICK", mirrored ? 1f - 0.150f : 0.150f, 0.76f, 0.120f, 0, 0, null, true));
    }

    void loadLayout(String layout) {
        if (layout == null || !layout.startsWith("v2;")) {
            loadDefaults();
            if (layout != null) {  // legacy NAME:x,y,r overrides (the runtime reads them the same way)
                for (String item : layout.split(";")) {
                    int colon = item.indexOf(':');
                    if (colon < 0) continue;
                    String id = item.substring(0, colon);
                    String[] v = item.substring(colon + 1).split(",");
                    if (v.length != 3) continue;
                    for (Piece p : pieces) if (p.id.equals(id)) {
                        try {
                            p.x = Float.parseFloat(v[0]);
                            p.y = Float.parseFloat(v[1]);
                            p.r = Float.parseFloat(v[2]);
                        } catch (NumberFormatException ignored) {
                        }
                    }
                }
            }
            return;
        }
        pieces.clear();
        boolean hasStick = false;
        String[] entries = layout.split(";");
        for (int ei = 1; ei < entries.length; ei++) {
            String item = entries[ei];
            if (item.isEmpty()) continue;
            int colon = item.indexOf(':');
            if (colon <= 0) continue;
            String id = item.substring(0, colon);
            String[] f = item.substring(colon + 1).split(",");
            if (f.length < 4) continue;
            float x, y, r;
            long mask, label;
            try {
                x = Float.parseFloat(f[0]);
                y = Float.parseFloat(f[1]);
                r = Float.parseFloat(f[2]);
                mask = parseLongAuto(f[3]);
                label = f.length > 4 ? parseLongAuto(f[4]) : 0;
            } catch (NumberFormatException e) {
                continue;
            }
            if (x < 0 || x > 1 || y < 0 || y > 1 || r <= 0.01f || r >= 0.3f) continue;
            if ("STICK".equals(id)) {
                pieces.add(makePiece(id, x, y, r, 0, 0, null, true));
                hasStick = true;
                continue;
            }
            if (mask == 0) continue;
            if (label == 0) label = labelForMask(mask);
            pieces.add(makePiece(id, x, y, r, mask, label, isDpadId(id) ? "dpad" : null, false));
        }
        if (pieces.isEmpty()) {
            loadDefaults();
            return;
        }
        if (!hasStick) ensureStick();
    }

    String serialize() {
        StringBuilder s = new StringBuilder("v2");
        for (Piece p : pieces) {
            s.append(';').append(p.id).append(':')
                    .append(String.format(Locale.US, "%.4f,%.4f,%.4f,0x%x,0x%x", p.x, p.y, p.r,
                            p.mask & 0xffffffffffffffffL, p.label & 0xffffffffL));
        }
        return s.toString();
    }

    String nextCustomId() {
        int n = 1;
        for (;;) {
            String id = "C" + n;
            boolean used = false;
            for (Piece p : pieces) if (p.id.equals(id)) { used = true; break; }
            if (!used) return id;
            n++;
        }
    }

    void saveLayout() {
        Map<String, String> config = Launcher.readConfig(configFile());
        config.put("NX_TOUCH_LAYOUT", serialize());
        if (!config.containsKey("NX_TOUCH_STYLE") || config.get("NX_TOUCH_STYLE").isEmpty())
            config.put("NX_TOUCH_STYLE", style);
        if (Launcher.writeConfig(configFile(), config)) {
            Toast.makeText(ControlsEditor.this, t("Controles guardados", "Controls saved"), Toast.LENGTH_SHORT).show();
            finish();
        } else {
            Toast.makeText(ControlsEditor.this, t("No se pudo guardar config.txt", "Could not write config.txt"),
                    Toast.LENGTH_LONG).show();
        }
    }

    void updateSelectionBar() {
        Piece p = view == null ? null : view.selectedPiece();
        boolean has = p != null;
        sizeDown.setEnabled(has);
        sizeUp.setEnabled(has);
        selTitle.setAlpha(has ? 1f : 0.55f);
        selSize.setAlpha(has ? 1f : 0.55f);
        float ba = has ? 1f : 0.35f;
        sizeDown.setAlpha(ba);
        sizeUp.setAlpha(ba);
        if (!has) {
            selTitle.setText(t("Toca una pieza", "Tap a piece"));
            selSize.setText("");
            padDirs.setVisibility(View.GONE);
            macroBtn.setEnabled(false);
            macroBtn.setAlpha(0.35f);
            deleteBtn.setEnabled(false);
            deleteBtn.setAlpha(0.35f);
            return;
        }
        boolean isDpad = p.group != null;
        padDirs.setVisibility(isDpad ? View.VISIBLE : View.GONE);
        if (isDpad) {
            for (int i = 0; i < padDirs.getChildCount(); i++) {
                Button b = (Button) padDirs.getChildAt(i);
                styleChip(b, PAD_IDS[i].equals(p.id));
            }
        }
        String name;
        if (p.stick) name = t("Stick", "Stick");
        else if (isDpad) {
            String arrow = "";
            for (int i = 0; i < PAD_IDS.length; i++) if (PAD_IDS[i].equals(p.id)) arrow = " " + PAD_LABELS[i];
            name = t("Cruceta", "D-pad") + arrow;
        } else name = labelString(p.label);
        if (!p.stick && p.group == null && Long.bitCount(p.mask) > 1)
            name += " (" + t("macro", "macro") + ")";
        selTitle.setText(name);
        selSize.setText(String.format(Locale.US, "%.1f%%", displayRadius(p) * 100f));
        boolean canEdit = !p.stick && p.group == null;
        macroBtn.setEnabled(canEdit);
        macroBtn.setAlpha(canEdit ? 1f : 0.35f);
        boolean canDelete = !p.stick;
        deleteBtn.setEnabled(canDelete);
        deleteBtn.setAlpha(canDelete ? 1f : 0.35f);
    }

    ScrollView scrollWrap(View content) {
        ScrollView sc = new ScrollView(this);
        sc.setFillViewport(true);
        sc.addView(content, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));
        return sc;
    }

    void styleChip(Button b, boolean on) {
        b.setBackgroundColor(on ? ACCENT : Color.rgb(52, 52, 66));
        b.setTextColor(on ? INK : Color.WHITE);
    }

    void openButtonDialog(final Piece editing) {
        final boolean[] on = new boolean[CATALOG.length];
        final long initial = editing != null ? editing.mask : 0;
        for (int i = 0; i < CATALOG.length; i++) on[i] = (initial & CATALOG[i].mask) != 0;

        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(14), dp(2), dp(14), dp(2));
        final TextView preview = new TextView(this);
        preview.setTextColor(ACCENT);
        preview.setTextSize(TypedValue.COMPLEX_UNIT_PX, dp(13f));
        preview.setTypeface(Typeface.DEFAULT_BOLD);
        preview.setPadding(dp(2), 0, dp(2), dp(4));
        box.addView(preview);
        final List<Button> chips = new ArrayList<>();
        final Runnable refresh = new Runnable() {
            @Override public void run() {
                long mask = 0;
                for (int i = 0; i < CATALOG.length; i++) if (on[i]) mask |= CATALOG[i].mask;
                for (int i = 0; i < CATALOG.length; i++) styleChip(chips.get(i), on[i]);
                preview.setText(mask == 0
                        ? t("Elige uno o varios botones (A+B = macro)", "Pick one or more buttons (A+B = macro)")
                        : t("Activa: ", "Presses: ") + labelString(labelForMask(mask)));
            }
        };
        for (int rowStart = 0; rowStart < CATALOG.length; rowStart += 4) {
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            for (int col = 0; col < 4; col++) {
                final int idx = rowStart + col;
                if (idx >= CATALOG.length) {
                    View spacer = new View(this);
                    row.addView(spacer, new LinearLayout.LayoutParams(0, 1, 1f));
                    continue;
                }
                final Button b = smallButton(CATALOG[idx].name, Color.rgb(52, 52, 66), Color.WHITE);
                b.setTextSize(TypedValue.COMPLEX_UNIT_PX, dp(11f));
                b.setPadding(dp(4), dp(5), dp(4), dp(5));
                b.setOnClickListener(new View.OnClickListener() {
                    @Override public void onClick(View v) {
                        on[idx] = !on[idx];
                        refresh.run();
                    }
                });
                chips.add(b);
                LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
                lp.setMargins(dp(2), dp(2), dp(2), dp(2));
                row.addView(b, lp);
            }
            box.addView(row, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.WRAP_CONTENT));
        }

        final AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(editing == null ? t("Añadir botón o macro", "Add button or macro")
                        : t("Botones que activa", "Buttons it presses"))
                .setView(scrollWrap(box))
                .setPositiveButton(editing == null ? t("Añadir", "Add") : t("Guardar", "Save"), null)
                .setNegativeButton(t("Cancelar", "Cancel"), null)
                .create();
        dialog.show();
        dialog.getButton(AlertDialog.BUTTON_POSITIVE).setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                long mask = 0;
                for (int i = 0; i < CATALOG.length; i++) if (on[i]) mask |= CATALOG[i].mask;
                if (mask == 0) {
                    preview.setText(t("Elige al menos un botón", "Pick at least one button"));
                    return;
                }
                if (editing == null) addCustomPiece(mask);
                else {
                    editing.mask = mask;
                    editing.label = labelForMask(mask);
                }
                dialog.dismiss();
                view.invalidate();
                updateSelectionBar();
            }
        });
        refresh.run();
    }

    void addCustomPiece(long mask) {
        Piece p = new Piece();
        p.id = nextCustomId();
        p.mask = mask;
        p.label = labelForMask(mask);
        p.stick = false;
        p.group = null;
        p.r = 0.060f;
        int n = customAdded++;
        p.x = 0.74f - 0.055f * (n % 5);
        p.y = 0.48f + 0.060f * ((n / 5) % 4);
        clampNewPiece(p);
        pieces.add(p);
        view.selectedId = p.id;
    }

    void clampNewPiece(Piece p) {
        float aspect = 20f / 9f;
        if (view != null && view.getWidth() > 0 && view.previewHeight() > 1f)
            aspect = view.previewWidth() / view.previewHeight();
        float rr = displayRadius(p);
        float rx = rr / aspect, ry = rr;
        if (rx > 0.45f) rx = 0.45f;
        if (ry > 0.45f) ry = 0.45f;
        p.x = clampF(p.x, rx, 1f - rx);
        p.y = clampF(p.y, ry, 1f - ry);
    }

    final class EditorView extends View {
        static final int MODE_NONE = 0, MODE_DRAG = 1, MODE_RESIZE = 2;
        final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        final RectF preview = new RectF();
        String selectedId;
        int mode = MODE_NONE;
        float lastX, lastY;
        boolean handleVisible;
        float handleX, handleY;
        List<Piece> resizePieces = new ArrayList<>();
        float[] resizeX, resizeY, resizeR;
        float resizeCx, resizeCy, resizeD0;

        EditorView(Context c) {
            super(c);
            paint.setTypeface(Typeface.DEFAULT_BOLD);
            setBackgroundColor(Color.rgb(9, 9, 14));
        }

        @Override
        protected void onSizeChanged(int w, int h, int oldw, int oldh) {
            super.onSizeChanged(w, h, oldw, oldh);
            updatePreview();
        }

        void updatePreview() {
            int w = getWidth(), h = getHeight();
            if (w <= 0 || h <= 0) return;
            int dw = getResources().getDisplayMetrics().widthPixels;
            int dh = getResources().getDisplayMetrics().heightPixels;
            float aspect = Math.max(1, Math.max(dw, dh)) / (float) Math.max(1, Math.min(dw, dh));
            float pw = w, ph = w / aspect;
            if (ph > h) {
                ph = h;
                pw = h * aspect;
            }
            float left = (w - pw) / 2f, top = (h - ph) / 2f;
            preview.set(left, top, left + pw, top + ph);
        }

        float previewWidth() { return Math.max(1f, preview.width()); }
        float previewHeight() { return Math.max(1f, preview.height()); }

        Piece selectedPiece() {
            if (selectedId == null) return null;
            for (Piece p : pieces) if (p.id.equals(selectedId)) return p;
            selectedId = null;
            return null;
        }

        List<Piece> selectedGroupPieces() {
            List<Piece> out = new ArrayList<>();
            Piece p = selectedPiece();
            if (p == null) return out;
            if (p.group != null) {
                for (Piece q : pieces) if (p.group.equals(q.group)) out.add(q);
            } else {
                out.add(p);
            }
            return out;
        }

        float[] halfF(int shape) {
            if (shape == SHAPE_WIDE) return new float[] {1.18f, 0.67f};
            if (shape == SHAPE_SMALL) return new float[] {0.875f, 0.594f};
            if (shape == SHAPE_DPAD) return new float[] {0.857f, 0.743f};
            return new float[] {1f, 1f};
        }

        float minR(Piece p) { return p.stick ? MIN_STICK_R : MIN_BUTTON_R; }
        float maxR(Piece p) { return p.stick ? MAX_STICK_R : MAX_BUTTON_R; }

        boolean overlaps(Piece p) {
            float w = previewWidth(), h = previewHeight();
            float rp = displayRadius(p) * h;
            for (Piece q : pieces) {
                if (q == p) continue;
                if (p.group != null && p.group.equals(q.group)) continue;
                float rq = displayRadius(q) * h;
                if (Math.hypot((p.x - q.x) * w, (p.y - q.y) * h) < rp + rq) return true;
            }
            return false;
        }

        // -/+ resize only the selected piece. On the d-pad that is the selected direction, kept inside its own
        // quadrant of the pad's box (its radius cannot reach the neighbouring arrows); the corner handle resizes the
        // whole pad box (positions and radii together).
        void scaleSelectedPiece(float factor) {
            Piece p = selectedPiece();
            if (p == null) return;
            float hi = maxR(p);
            if (p.group != null) {
                float aspect = previewWidth() / previewHeight();
                float nearest = 1e9f;
                for (Piece q : pieces)
                    if (q != p && p.group.equals(q.group))
                        nearest = Math.min(nearest, (float) Math.hypot((p.x - q.x) * aspect, p.y - q.y));
                if (nearest < 1e8f) hi = Math.min(hi, nearest * 0.48f);
            }
            p.r = clampF(p.r * factor, minR(p), hi);
            invalidate();
        }

        RectF groupPixelBounds(List<Piece> list, float pad, float left, float top, float w, float h) {
            float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
            for (Piece p : list) {
                float cx = left + p.x * w, cy = top + p.y * h, r = displayRadius(p) * h;
                float hw, hh;
                if (p.stick) {
                    hw = r;
                    hh = r;
                } else {
                    float[] f = halfF(shapeOf(p));
                    hw = r * f[0];
                    hh = r * f[1];
                }
                minX = Math.min(minX, cx - hw);
                maxX = Math.max(maxX, cx + hw);
                minY = Math.min(minY, cy - hh);
                maxY = Math.max(maxY, cy + hh);
            }
            return new RectF(minX - pad, minY - pad, maxX + pad, maxY + pad);
        }

        Piece pickPiece(float x, float y) {
            float left = preview.left, top = preview.top, w = previewWidth(), h = previewHeight();
            Piece best = null;
            float bestD = 1e9f;
            for (Piece p : pieces) {
                float cx = left + p.x * w, cy = top + p.y * h;
                float r = displayRadius(p) * h;
                if (!p.stick && shapeOf(p) == SHAPE_WIDE) r *= 1.12f;
                float d = (float) Math.hypot(x - cx, y - cy) / Math.max(1f, r);
                if (d < 1.25f && d < bestD) {
                    bestD = d;
                    best = p;
                }
            }
            return best;
        }

        @Override
        protected void onDraw(Canvas c) {
            if (preview.width() <= 0) updatePreview();
            float left = preview.left, top = preview.top;
            float w = previewWidth(), h = previewHeight();
            paint.setPathEffect(null);
            paint.setStrokeCap(Paint.Cap.BUTT);
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(Color.rgb(14, 14, 22));
            c.drawRect(preview, paint);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(dp(1));
            paint.setColor(Color.argb(70, 255, 255, 255));
            c.drawRect(preview, paint);

            List<Piece> padGroup = new ArrayList<>();
            for (Piece p : pieces) if ("dpad".equals(p.group)) padGroup.add(p);
            Piece selP = selectedPiece();
            boolean padSelected = selP != null && selP.group != null;
            if (!padGroup.isEmpty() && !padSelected) {  // the d-pad's own box (cage), faint when not being edited
                RectF cage = groupPixelBounds(padGroup, dp(7), left, top, w, h);
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(dp(1.2f));
                paint.setColor(Color.argb(70, 255, 255, 255));
                paint.setPathEffect(new DashPathEffect(new float[] {dp(4), dp(4)}, 0));
                c.drawRoundRect(cage, dp(8), dp(8), paint);
                paint.setPathEffect(null);
            }
            for (Piece p : pieces) {
                float cx = left + p.x * w, cy = top + p.y * h, r = displayRadius(p) * h;
                drawPiece(c, p, cx, cy, r, overlaps(p));
            }

            handleVisible = false;
            List<Piece> sel = selectedGroupPieces();
            if (!sel.isEmpty()) {
                float pad = dp(4);
                RectF box = groupPixelBounds(sel, pad, left, top, w, h);
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(dp(1.5f));
                paint.setColor(Color.argb(220, 255, 205, 0));
                paint.setPathEffect(new DashPathEffect(new float[] {dp(6), dp(4)}, 0));
                c.drawRoundRect(box, dp(6), dp(6), paint);
                paint.setPathEffect(null);
                if (padSelected) {  // the direction -/+ edits, inside the pad box
                    float cx = left + selP.x * w, cy = top + selP.y * h, r = displayRadius(selP) * h;
                    float[] f = halfF(shapeOf(selP));
                    paint.setStyle(Paint.Style.STROKE);
                    paint.setStrokeWidth(dp(2f));
                    paint.setColor(ACCENT);
                    c.drawRoundRect(new RectF(cx - r * f[0], cy - r * f[1], cx + r * f[0], cy + r * f[1]),
                            r * 0.28f, r * 0.28f, paint);
                }
                float hx = box.right, hy = box.bottom;
                hx = clampF(hx, preview.left + dp(12), preview.right - dp(12));
                hy = clampF(hy, preview.top + dp(12), preview.bottom - dp(12));
                handleX = hx;
                handleY = hy;
                handleVisible = true;
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(ACCENT);
                c.drawCircle(hx, hy, dp(9), paint);
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(dp(1.8f));
                paint.setColor(INK);
                c.drawCircle(hx, hy, dp(9), paint);
                float q = dp(3.5f);
                c.drawLine(hx - q, hy + q, hx + q, hy - q, paint);
                c.drawLine(hx - q, hy + q, hx - q + dp(3f), hy + q, paint);
                c.drawLine(hx + q, hy - q, hx + q - dp(3f), hy - q, paint);
            }
        }

        void drawBadRect(Canvas c, RectF rc, float corner) {
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(dp(2.5f));
            paint.setColor(Color.rgb(255, 60, 60));
            c.drawRoundRect(rc, corner, corner, paint);
        }

        void drawBadCircle(Canvas c, float cx, float cy, float r) {
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(dp(2.5f));
            paint.setColor(Color.rgb(255, 60, 60));
            c.drawCircle(cx, cy, r, paint);
        }

        void drawLabel(Canvas c, String text, float cx, float cy, float maxW, float maxH, int color, Typeface tf,
                       float baseSize) {
            if (text == null || text.isEmpty()) return;
            paint.setStyle(Paint.Style.FILL);
            paint.setPathEffect(null);
            paint.setStrokeCap(Paint.Cap.BUTT);
            paint.setTypeface(tf);
            paint.setTextAlign(Paint.Align.CENTER);
            paint.setColor(color);
            float size = baseSize;
            paint.setTextSize(size);
            float tw = paint.measureText(text);
            if (tw > maxW && tw > 0) {
                size *= maxW / tw;
                paint.setTextSize(size);
            }
            Paint.FontMetrics fm = paint.getFontMetrics();
            float th = fm.descent - fm.ascent;
            if (th > maxH && th > 0) {
                size *= maxH / th;
                paint.setTextSize(size);
            }
            float ty = cy - (paint.ascent() + paint.descent()) / 2f;
            c.drawText(text, cx, ty, paint);
        }

        void drawStick(Canvas c, float cx, float cy, float r, boolean bad) {
            int paper = Color.rgb(243, 236, 217);
            int yellow = Color.rgb(255, 210, 74);
            int white = Color.rgb(242, 246, 255);
            RectF oval = new RectF(cx - r, cy - r, cx + r, cy + r);
            if ("classic".equals(style)) {
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(bad ? Color.argb(150, 230, 0, 18) : Color.argb(80, 255, 255, 255));
                c.drawCircle(cx, cy, r, paint);
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(dp(2));
                paint.setColor(bad ? Color.rgb(255, 60, 60) : Color.argb(220, 255, 255, 255));
                c.drawCircle(cx, cy, r, paint);
                drawLabel(c, "Stick", cx, cy, r * 1.6f, r * 1.2f, Color.WHITE, Typeface.DEFAULT_BOLD, r * 0.35f);
                return;
            }
            if ("crt".equals(style)) {
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(Color.argb(140, 8, 16, 24));
                c.drawCircle(cx, cy, r, paint);
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(Math.max(dp(1.6f), r * 0.035f));
                paint.setColor(yellow);
                c.drawCircle(cx, cy, r, paint);
                float ir = r * 0.76f;
                RectF io = new RectF(cx - ir, cy - ir, cx + ir, cy + ir);
                paint.setStrokeWidth(dp(1.5f));
                paint.setColor(Color.argb(115, 255, 210, 74));
                paint.setPathEffect(new DashPathEffect(new float[] {dp(4), dp(5)}, 0));
                c.drawCircle(cx, cy, ir, paint);
                paint.setPathEffect(null);
                drawLabel(c, "Stick", cx, cy, r * 1.4f, r * 1.0f, yellow, Typeface.MONOSPACE, r * 0.35f);
                if (bad) drawBadCircle(c, cx, cy, r);
                return;
            }
            if ("sumi".equals(style)) {
                eyeCircle(c, cx, cy, r, paper, bad, true);
                drawLabel(c, "Stick", cx, cy, r * 1.4f, r * 1.0f, Color.rgb(255, 247, 230), Typeface.DEFAULT_BOLD,
                        r * 0.35f);
                return;
            }
            // glitch (minimalist)
            float off = Math.max(dp(1f), r * 0.026f);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(Math.max(dp(1.4f), r * 0.026f));
            paint.setColor(Color.argb(95, 77, 225, 255));
            c.drawCircle(cx - off, cy, r, paint);
            paint.setColor(Color.argb(95, 255, 77, 109));
            c.drawCircle(cx + off, cy, r, paint);
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(Color.argb(165, 6, 10, 16));
            c.drawCircle(cx, cy, r, paint);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(Math.max(dp(1.5f), r * 0.026f));
            paint.setColor(white);
            c.drawCircle(cx, cy, r, paint);
            float ir = r * 0.76f;
            paint.setStrokeWidth(dp(1.2f));
            paint.setColor(Color.argb(100, 77, 225, 255));
            paint.setPathEffect(new DashPathEffect(new float[] {dp(4), dp(5)}, 0));
            c.drawCircle(cx, cy, ir, paint);
            paint.setPathEffect(null);
            drawLabel(c, "Stick", cx, cy, r * 1.4f, r * 1.0f, white, Typeface.MONOSPACE, r * 0.35f);
            if (bad) drawBadCircle(c, cx, cy, r);
        }

        // Sumi-e enso circle (ink disc, paper brush ring with a gap, optional red pressed ring not used in preview).
        void eyeCircle(Canvas c, float cx, float cy, float eff, int paper, boolean bad, boolean stick) {
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(Color.argb(145, 12, 11, 10));
            c.drawCircle(cx, cy, eff, paint);
            RectF oval = new RectF(cx - eff, cy - eff, cx + eff, cy + eff);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(Math.max(dp(2f), eff * 0.105f));
            paint.setStrokeCap(Paint.Cap.ROUND);
            paint.setColor(paper);
            c.drawArc(oval, -140, 310, false, paint);
            paint.setStrokeCap(Paint.Cap.BUTT);
            if (bad) drawBadCircle(c, cx, cy, eff);
        }

        void drawPiece(Canvas c, Piece p, float cx, float cy, float r, boolean bad) {
            if (p.stick) {
                drawStick(c, cx, cy, r, bad);
                return;
            }
            int shape = shapeOf(p);
            float[] f = halfF(shape);
            float hw = r * f[0], hh = r * f[1];
            float corner = r * ((shape == SHAPE_DPAD || shape == SHAPE_SMALL) ? 0.30f : 0.26f);
            String text = labelString(p.label);
            int white = Color.rgb(242, 246, 255);
            if ("classic".equals(style)) {
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(bad ? Color.argb(150, 230, 0, 18) : Color.argb(80, 255, 255, 255));
                c.drawCircle(cx, cy, r, paint);
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(dp(2));
                paint.setColor(bad ? Color.rgb(255, 60, 60) : Color.argb(220, 255, 255, 255));
                c.drawCircle(cx, cy, r, paint);
                drawLabel(c, text, cx, cy, r * 1.6f, r * 1.4f, Color.WHITE, Typeface.DEFAULT_BOLD, r * 0.85f);
                return;
            }
            if ("crt".equals(style)) {
                RectF rc = new RectF(cx - hw, cy - hh, cx + hw, cy + hh);
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(Color.argb(108, 8, 16, 24));
                c.drawRoundRect(rc, corner, corner, paint);
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(Math.max(dp(1.5f), r * 0.05f));
                paint.setColor(Color.rgb(255, 210, 74));
                c.drawRoundRect(rc, corner, corner, paint);
                float inset = r * 0.12f;
                if (hw - inset > 0 && hh - inset > 0) {
                    RectF ri = new RectF(cx - hw + inset, cy - hh + inset, cx + hw - inset, cy + hh - inset);
                    paint.setStrokeWidth(dp(1));
                    paint.setColor(Color.argb(32, 255, 210, 74));
                    float ic = Math.max(corner - inset, r * 0.05f);
                    c.drawRoundRect(ri, ic, ic, paint);
                }
                int tcol = shape == SHAPE_SMALL ? Color.rgb(94, 242, 255) : Color.rgb(255, 210, 74);
                drawLabel(c, text, cx, cy, hw * 1.66f, hh * 1.46f, tcol, Typeface.MONOSPACE,
                        r * (shape == SHAPE_WIDE ? 0.82f : 0.98f));
                if (bad) drawBadRect(c, rc, corner);
                return;
            }
            if ("sumi".equals(style)) {
                int paper = Color.rgb(243, 236, 217);
                if (shape == SHAPE_WIDE) {
                    float eff = r * 0.68f;
                    float sw = eff * 1.12f, sh = eff * 0.98f, cr = eff * 0.20f;
                    RectF rc = new RectF(cx - sw, cy - sh, cx + sw, cy + sh);
                    paint.setStyle(Paint.Style.FILL);
                    paint.setColor(Color.rgb(199, 55, 55));
                    c.drawRoundRect(rc, cr, cr, paint);
                    paint.setStyle(Paint.Style.STROKE);
                    paint.setStrokeWidth(Math.max(dp(1.2f), r * 0.03f));
                    paint.setColor(paper);
                    c.drawRoundRect(rc, cr, cr, paint);
                    RectF ri = new RectF(cx - sw + eff * 0.18f, cy - sh + eff * 0.18f,
                            cx + sw - eff * 0.18f, cy + sh - eff * 0.18f);
                    paint.setStrokeWidth(dp(1));
                    paint.setColor(Color.argb(150, 243, 236, 217));
                    c.drawRoundRect(ri, cr * 0.5f, cr * 0.5f, paint);
                    drawLabel(c, text, cx, cy, sw * 1.55f, sh * 1.35f, Color.rgb(255, 247, 230),
                            Typeface.DEFAULT_BOLD, r * 0.72f);
                    if (bad) drawBadRect(c, rc, cr);
                    return;
                }
                float eff = r * (shape == SHAPE_DPAD ? 0.82f : shape == SHAPE_SMALL ? 0.74f : 1f);
                eyeCircle(c, cx, cy, eff, paper, bad, false);
                drawLabel(c, text, cx, cy, eff * 1.25f, eff * 1.25f, Color.rgb(255, 247, 230),
                        Typeface.DEFAULT_BOLD, eff * (shape == SHAPE_SMALL ? 0.95f : 0.9f));
                return;
            }
            // glitch (minimalist)
            RectF rc = new RectF(cx - hw, cy - hh, cx + hw, cy + hh);
            float bw = Math.max(dp(1.4f), r * 0.030f);
            float off = Math.max(dp(1f), r * 0.026f);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(bw);
            paint.setColor(Color.argb(95, 77, 225, 255));
            c.drawRoundRect(new RectF(rc.left - off, rc.top, rc.right - off, rc.bottom), corner, corner, paint);
            paint.setColor(Color.argb(95, 255, 77, 109));
            c.drawRoundRect(new RectF(rc.left + off, rc.top, rc.right + off, rc.bottom), corner, corner, paint);
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(Color.argb(210, 6, 10, 16));
            c.drawRoundRect(rc, corner, corner, paint);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(bw);
            paint.setColor(white);
            c.drawRoundRect(rc, corner, corner, paint);
            drawLabel(c, text, cx, cy, hw * 1.68f, hh * 1.42f, white, Typeface.MONOSPACE,
                    r * (shape == SHAPE_WIDE ? 0.78f : 0.95f));
            if (bad) drawBadRect(c, rc, corner);
        }

        @Override
        public boolean onTouchEvent(MotionEvent e) {
            if (preview.width() <= 0) updatePreview();
            float left = preview.left, top = preview.top;
            float w = previewWidth(), h = previewHeight();
            float x = e.getX(), y = e.getY();
            switch (e.getActionMasked()) {
                case MotionEvent.ACTION_DOWN: {
                    if (x < left || x > preview.right || y < top || y > preview.bottom) {
                        mode = MODE_NONE;
                        selectedId = null;
                        updateSelectionBar();
                        invalidate();
                        return true;
                    }
                    // The resize handle (selected piece/group) takes priority over selecting another piece.
                    if (handleVisible && Math.hypot(x - handleX, y - handleY) <= dp(24)) {
                        resizePieces = selectedGroupPieces();
                        int n = resizePieces.size();
                        if (n > 0) {
                            resizeX = new float[n];
                            resizeY = new float[n];
                            resizeR = new float[n];
                            float cx = 0, cy = 0;
                            for (int i = 0; i < n; i++) {
                                Piece p = resizePieces.get(i);
                                resizeX[i] = p.x;
                                resizeY[i] = p.y;
                                resizeR[i] = p.r;
                                cx += p.x;
                                cy += p.y;
                            }
                            resizeCx = left + cx / n * w;
                            resizeCy = top + cy / n * h;
                            resizeD0 = Math.max(dp(6), (float) Math.hypot(x - resizeCx, y - resizeCy));
                            mode = MODE_RESIZE;
                            return true;
                        }
                    }
                    Piece hit = pickPiece(x, y);
                    if (hit != null) {
                        selectedId = hit.id;
                        mode = MODE_DRAG;
                        lastX = x;
                        lastY = y;
                        updateSelectionBar();
                    } else {
                        selectedId = null;
                        mode = MODE_NONE;
                        updateSelectionBar();
                    }
                    invalidate();
                    return true;
                }
                case MotionEvent.ACTION_MOVE: {
                    if (mode == MODE_DRAG) {
                        float dx = (x - lastX) / w, dy = (y - lastY) / h;
                        List<Piece> sel = selectedGroupPieces();
                        for (Piece p : sel) {
                            float rx = displayRadius(p) * h / w, ry = displayRadius(p);
                            dx = Math.max(rx - p.x, Math.min(1f - rx - p.x, dx));
                            dy = Math.max(ry - p.y, Math.min(1f - ry - p.y, dy));
                        }
                        for (Piece p : sel) {
                            p.x += dx;
                            p.y += dy;
                        }
                        lastX = x;
                        lastY = y;
                        invalidate();
                    } else if (mode == MODE_RESIZE && resizePieces != null && resizePieces.size() > 0) {
                        float dist = (float) Math.hypot(x - resizeCx, y - resizeCy);
                        float ratio = Math.max(0.05f, dist / resizeD0);
                        float lo = 0.01f, hi = 100f;
                        for (int i = 0; i < resizePieces.size(); i++) {
                            Piece p = resizePieces.get(i);
                            lo = Math.max(lo, minR(p) / resizeR[i]);
                            hi = Math.min(hi, maxR(p) / resizeR[i]);
                        }
                        if (lo > hi) lo = hi = 1f;
                        ratio = clampF(ratio, lo, hi);
                        float aspect = previewWidth() / previewHeight();
                        float cfx = (resizeCx - left) / w, cfy = (resizeCy - top) / h;
                        for (int i = 0; i < resizePieces.size(); i++) {
                            Piece p = resizePieces.get(i);
                            p.r = resizeR[i] * ratio;
                            p.x = cfx + (resizeX[i] - cfx) * ratio;
                            p.y = cfy + (resizeY[i] - cfy) * ratio;
                            float rr = displayRadius(p);
                            float rx = rr / aspect, ry = rr;
                            p.x = clampF(p.x, rx, 1f - rx);
                            p.y = clampF(p.y, ry, 1f - ry);
                        }
                        updateSelectionBar();
                        invalidate();
                    }
                    return true;
                }
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_CANCEL:
                    mode = MODE_NONE;
                    invalidate();
                    return true;
                default:
                    return true;
            }
        }
    }
}
