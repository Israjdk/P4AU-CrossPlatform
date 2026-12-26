package io.github.p4aurecomp;

import android.app.Activity;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.os.Bundle;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.util.Locale;
import java.util.Map;

/**
 * Drag the on-screen controls where you want them; the game draws them there (NX_TOUCH_LAYOUT in config.txt, read by
 * runtime/src/touch_layout.cpp). The d-pad and the six-button panel (R Y X / ZR B A) move as a whole; L, ZL, L3, R3,
 * - and + one by one (L3 = One More Cancel, R3 = Burst);
 * the stick's ring too (STICK: the stick takes the touches of the half of the screen it is on). Controls that touch
 * each other are drawn red.
 *
 * The editor shows a landscape preview with the same aspect ratio as the game (so the 0..1 fractions mean the same)
 * and keeps the help text and the Restore/Cancel/Save buttons in compact bars above and below the preview: they never
 * overlap or steal touches from the controls being moved.
 */
public class ControlsEditor extends Activity {
    // The game's layout (a copy of kP4AU and the stick's place in runtime/src/touch_layout.cpp): name, label, x, y
    // (0..1 across the landscape screen), radius (a fraction of its height), group (moved together: the six-button
    // panel R Y X / ZR B A is one).
    static final String[] NAMES = {"A", "B", "X", "Y", "R", "ZR", "L", "ZL", "MINUS", "PLUS", "UP", "DOWN", "LEFT",
            "RIGHT", "STICK", "L3", "R3"};
    static final String[] LABELS = {"A", "B", "X", "Y", "R", "ZR", "L", "ZL", "−", "+", "▲", "▼", "◀", "▶", "", "L3", "R3"};
    static final float[][] DEFAULTS = {
            {0.950f, 0.80f, 0.070f}, {0.855f, 0.80f, 0.070f}, {0.925f, 0.58f, 0.070f}, {0.830f, 0.58f, 0.070f},
            {0.735f, 0.58f, 0.060f}, {0.760f, 0.80f, 0.060f}, {0.055f, 0.08f, 0.052f}, {0.055f, 0.24f, 0.052f},
            {0.440f, 0.07f, 0.045f}, {0.560f, 0.07f, 0.045f},
            {0.135f, 0.31f, 0.048f}, {0.135f, 0.49f, 0.048f}, {0.085f, 0.40f, 0.048f}, {0.185f, 0.40f, 0.048f},
            {0.150f, 0.76f, 0.120f},
            {0.645f, 0.58f, 0.052f}, {0.670f, 0.80f, 0.052f}};
    static final int[] GROUP = {0, 0, 0, 0, 0, 0, 3, 4, 5, 6, 7, 7, 7, 7, 8, 9, 10};
    static final int STICK = 14;

    final boolean es = Locale.getDefault().getLanguage().equals("es");
    float[][] pos = new float[NAMES.length][];
    float sizeScale = 1;
    EditorView view;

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
        reset("1".equals(config.get("NX_TOUCH_MIRROR")));
        parse(config.get("NX_TOUCH_LAYOUT"));

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.rgb(16, 14, 4));
        root.setPadding(dp(8), dp(4), dp(8), dp(4));

        // Compact help strip: fixed px size (dp) so a huge system font scale cannot cover the controls.
        TextView help = new TextView(this);
        help.setText(t("Arrastra cada boton a su sitio. La cruceta y el panel de 6 botones se mueven juntos; L3 y R3 por separado. Rojo = se tocan.",
                "Drag each button into place. The d-pad and the 6-button panel move together; L3 and R3 separately. Red = overlap."));
        help.setTextColor(Color.rgb(220, 220, 230));
        help.setTextSize(TypedValue.COMPLEX_UNIT_PX, dp(11.5f));
        help.setGravity(Gravity.CENTER);
        help.setMaxLines(2);
        help.setLineSpacing(0f, 1.05f);
        help.setPadding(dp(4), dp(2), dp(4), dp(4));
        root.addView(help, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        view = new EditorView(this);
        root.addView(view, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));

        LinearLayout bar = new LinearLayout(this);
        bar.setGravity(Gravity.CENTER);
        bar.setPadding(0, dp(4), 0, dp(2));
        Button restore = button(t("Restablecer", "Reset"), Color.rgb(62, 62, 76), Color.WHITE);
        Button cancel = button(t("Cancelar", "Cancel"), Color.rgb(62, 62, 76), Color.WHITE);
        Button save = button(t("Guardar", "Save"), Color.rgb(255, 205, 0), Color.rgb(20, 20, 24));
        restore.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                reset("1".equals(Launcher.readConfig(configFile()).get("NX_TOUCH_MIRROR")));
                view.invalidate();
            }
        });
        cancel.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) { finish(); }
        });
        save.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                Map<String, String> config = Launcher.readConfig(configFile());
                config.put("NX_TOUCH_LAYOUT", serialize());
                if (Launcher.writeConfig(configFile(), config)) {
                    Toast.makeText(ControlsEditor.this, t("Controles guardados", "Controls saved"), Toast.LENGTH_SHORT).show();
                    finish();
                } else {
                    Toast.makeText(ControlsEditor.this, t("No se pudo guardar config.txt", "Could not write config.txt"),
                            Toast.LENGTH_LONG).show();
                }
            }
        });
        for (Button b : new Button[] {restore, cancel, save}) {
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            lp.leftMargin = dp(4);
            lp.rightMargin = dp(4);
            bar.addView(b, lp);
        }
        root.addView(bar, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        setContentView(root);
        hideSystemBars();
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

    Button button(String text, int color, int textColor) {
        Button b = new Button(this);
        b.setText(text);
        b.setAllCaps(false);
        b.setTextColor(textColor);
        b.setBackgroundColor(color);
        b.setTextSize(TypedValue.COMPLEX_UNIT_PX, dp(12));
        b.setTypeface(Typeface.DEFAULT_BOLD);
        b.setMinWidth(0);
        b.setMinimumWidth(0);
        b.setMinHeight(0);
        b.setMinimumHeight(0);
        b.setIncludeFontPadding(false);
        b.setPadding(dp(12), dp(6), dp(12), dp(6));
        b.setStateListAnimator(null);
        return b;
    }

    void reset(boolean mirrored) {
        for (int i = 0; i < NAMES.length; i++) pos[i] = DEFAULTS[i].clone();
        if (mirrored) pos[STICK][0] = 1 - pos[STICK][0];
    }

    void parse(String layout) {  // NAME:x,y,r;... (what serialize() writes; the runtime reads the same)
        if (layout == null) return;
        for (String item : layout.split(";")) {
            int colon = item.indexOf(':');
            if (colon < 0) continue;
            String[] v = item.substring(colon + 1).split(",");
            for (int i = 0; i < NAMES.length && v.length == 3; i++)
                if (NAMES[i].equals(item.substring(0, colon))) {
                    try {
                        pos[i] = new float[] {Float.parseFloat(v[0]), Float.parseFloat(v[1]), Float.parseFloat(v[2])};
                    } catch (NumberFormatException ignored) {
                    }
                }
        }
    }

    String serialize() {
        StringBuilder s = new StringBuilder();
        for (int i = 0; i < NAMES.length; i++) {
            if (s.length() > 0) s.append(';');
            s.append(String.format(Locale.US, "%s:%.4f,%.4f,%.4f", NAMES[i], pos[i][0], pos[i][1], pos[i][2]));
        }
        return s.toString();
    }

    int dp(float v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    final class EditorView extends View {
        final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        final RectF preview = new RectF();
        int group = -1;
        float lastX, lastY;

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

        float radius(int i) {  // pixels: the stick's ring keeps its size, the buttons follow NX_TOUCH_SIZE
            return pos[i][2] * (i == STICK ? 1 : sizeScale) * previewHeight();
        }

        boolean touches(int i) {
            float w = previewWidth(), h = previewHeight();
            for (int j = 0; j < NAMES.length; j++)
                if (GROUP[j] != GROUP[i]
                        && Math.hypot((pos[i][0] - pos[j][0]) * w, (pos[i][1] - pos[j][1]) * h) < radius(i) + radius(j))
                    return true;
            return false;
        }

        @Override
        protected void onDraw(Canvas c) {
            if (preview.width() <= 0) updatePreview();
            float left = preview.left, top = preview.top;
            float w = previewWidth(), h = previewHeight();
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(Color.rgb(14, 14, 22));
            c.drawRect(preview, paint);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(dp(1));
            paint.setColor(Color.argb(70, 255, 255, 255));
            c.drawRect(preview, paint);

            for (int i = 0; i < NAMES.length; i++) {
                float cx = left + pos[i][0] * w, cy = top + pos[i][1] * h, r = radius(i);
                boolean bad = touches(i), held = GROUP[i] == group;
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(bad ? Color.argb(150, 230, 0, 18) : Color.argb(held ? 140 : 80, 255, 255, 255));
                c.drawCircle(cx, cy, r, paint);
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(dp(2));
                paint.setColor(bad ? Color.rgb(255, 60, 60) : Color.argb(220, 255, 255, 255));
                c.drawCircle(cx, cy, r, paint);
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(Color.WHITE);
                paint.setTextAlign(Paint.Align.CENTER);
                String label = i == STICK ? t("Stick", "Stick") : LABELS[i];
                paint.setTextSize(i == STICK ? r * 0.35f : r * 0.8f);
                c.drawText(label, cx, cy - (paint.ascent() + paint.descent()) / 2, paint);
            }
        }

        @Override
        public boolean onTouchEvent(MotionEvent e) {
            if (preview.width() <= 0) updatePreview();
            float left = preview.left, top = preview.top;
            float w = previewWidth(), h = previewHeight();
            float x = e.getX(), y = e.getY();
            if (x < left || x > preview.right || y < top || y > preview.bottom) {
                group = -1;
                invalidate();
                return false;
            }
            float px = (x - left) / w, py = (y - top) / h;
            switch (e.getActionMasked()) {
                case MotionEvent.ACTION_DOWN: {
                    group = -1;
                    float best = 1e9f;
                    for (int i = 0; i < NAMES.length; i++) {
                        float d = (float) Math.hypot(px - pos[i][0], py - pos[i][1]) * h / radius(i);
                        if (d < 1.3f && d < best) {
                            best = d;
                            group = GROUP[i];
                        }
                    }
                    lastX = x;
                    lastY = y;
                    invalidate();
                    return true;
                }
                case MotionEvent.ACTION_MOVE: {
                    if (group < 0) return true;
                    float dx = (x - lastX) / w, dy = (y - lastY) / h;
                    // The whole group stays inside the preview: the move is cut where its first member would leave it.
                    for (int i = 0; i < NAMES.length; i++) {
                        if (GROUP[i] != group) continue;
                        float rx = radius(i) / w, ry = radius(i) / h;
                        dx = Math.max(rx - pos[i][0], Math.min(1 - rx - pos[i][0], dx));
                        dy = Math.max(ry - pos[i][1], Math.min(1 - ry - pos[i][1], dy));
                    }
                    for (int i = 0; i < NAMES.length; i++)
                        if (GROUP[i] == group) {
                            pos[i][0] += dx;
                            pos[i][1] += dy;
                        }
                    lastX = x;
                    lastY = y;
                    invalidate();
                    return true;
                }
                default:
                    group = -1;
                    invalidate();
                    return true;
            }
        }
    }
}
