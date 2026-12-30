package io.github.p4aurecomp;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.DialogInterface;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ShortcutInfo;
import android.content.pm.ShortcutManager;
import android.content.res.ColorStateList;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.Icon;

import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import android.provider.Settings;
import android.system.Os;
import android.text.InputType;
import android.text.TextUtils;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.CompoundButton;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.HorizontalScrollView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Switch;
import android.widget.TextView;
import android.widget.Toast;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileOutputStream;
import java.io.FileReader;
import java.io.FileWriter;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.io.OutputStreamWriter;
import java.net.HttpURLConnection;
import java.nio.charset.StandardCharsets;
import java.net.URL;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

import org.json.JSONObject;

/**
 * The home screen in front of the game (a NativeActivity, libp4au.so): checks for the player's data in Internal
 * storage/Persona 4 Arena Ultimax, shows options, allows on-device shader compilation directly from the NSP (zero PC
 * required), and writes config.txt.
 *
 * Performance mode (NX_PERF_MODE) can be switched on and off in one tap: on lowers the 3D scene render scale
 * (NX_SCENE_SCALE, default 0.5) while keeping the UI at the selected screen resolution; off restores the original
 * 1280x768 3D picture (NX_SCENE_SCALE=1.0). Screen resolution can be 480p, 540p, 600p, 720p or 1080p.
 * Other lines of config.txt are kept as they were. A private build for the owner of the game: never published.
 */
public class Launcher extends Activity {
    static final String DATA = "Persona 4 Arena Ultimax";
    static final int PICK_GAME = 1, PICK_KEYS = 2, PREPARE = 3, PICK_DRIVER = 4, PICK_ICON = 5, PICK_UPDATE = 6,
            PICK_OST = 7;

    // Midnight Channel (reference mockup): deep navy background with scanlines and diagonal gold stripes, slanted
    // yellow/indigo tabs and buttons, gold-outlined cards with clipped corners.
    static final int BG = Color.rgb(11, 14, 29);
    static final int CARD = Color.rgb(20, 23, 43);
    static final int CARD_STROKE = Color.rgb(42, 46, 72);
    static final int GOLD = Color.rgb(183, 154, 62);
    static final int CHIP = Color.rgb(41, 45, 77);
    static final int ACCENT = Color.rgb(230, 189, 69);
    static final int RED = Color.rgb(226, 75, 90);
    static final int BLUE = Color.rgb(98, 183, 255);
    static final int TEXT = Color.rgb(244, 244, 251);
    static final int MUTED = Color.rgb(163, 167, 190);

    Drawable midnightBg() {
        return new GradientDrawable(GradientDrawable.Orientation.TOP_BOTTOM,
                new int[] {Color.rgb(19, 22, 43), BG, Color.rgb(9, 11, 22)});
    }

    final class MidnightBackdropView extends View {
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        MidnightBackdropView() { super(Launcher.this); }
        @Override protected void onDraw(Canvas c) {
            int w = getWidth(), h = getHeight();
            p.setStyle(Paint.Style.FILL);
            p.setShader(new LinearGradient(0, 0, 0, h,
                    new int[] {Color.rgb(19, 22, 43), BG, Color.rgb(9, 11, 22)}, null, Shader.TileMode.CLAMP));
            c.drawRect(0, 0, w, h, p);
            p.setShader(null);
            // Diagonal gold stripes across the header/tabs band.
            c.save();
            c.clipRect(0, 0, w, dp(148));
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(dp(16));
            p.setColor(Color.argb(34, 210, 176, 70));
            for (int x = -dp(160); x < w + dp(160); x += dp(72)) c.drawLine(x, dp(148), x + dp(148), 0, p);
            c.restore();
            // Subtle scanlines over the whole screen.
            p.setStyle(Paint.Style.FILL);
            p.setColor(Color.argb(18, 0, 0, 0));
            for (int y = 0; y < h; y += dp(4)) c.drawRect(0, y, w, y + Math.max(1, dp(1)), p);
        }
    }

    final class ChannelCard extends LinearLayout {
        ChannelCard() {
            super(Launcher.this);
            setWillNotDraw(false);
            setOrientation(VERTICAL);
        }
        @Override protected void onDraw(Canvas c) {
            float w = getWidth(), h = getHeight(), cut = dp(10);
            Path path = new Path();
            path.moveTo(0, 0);
            path.lineTo(w - cut, 0);
            path.lineTo(w, cut);
            path.lineTo(w, h - cut);
            path.lineTo(w - cut, h);
            path.lineTo(0, h);
            path.close();
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            p.setStyle(Paint.Style.FILL);
            p.setColor(CARD);
            c.drawPath(path, p);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(Math.max(dp(1), 1.4f * getResources().getDisplayMetrics().density));
            p.setColor(GOLD);
            c.drawPath(path, p);
        }
    }

    final class ChannelButton extends Button {
        private boolean accent;
        ChannelButton(Context ctx, boolean accent) {
            super(ctx);
            this.accent = accent;
        }
        void setAccent(boolean on) { accent = on; invalidate(); }
        @Override protected void onDraw(Canvas c) {
            float w = getWidth(), h = getHeight(), s = dp(8);
            Path path = new Path();
            path.moveTo(s, 0);
            path.lineTo(w, 0);
            path.lineTo(w - s, h);
            path.lineTo(0, h);
            path.close();
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            p.setStyle(Paint.Style.FILL);
            p.setColor(accent ? ACCENT : CHIP);
            c.drawPath(path, p);
            if (accent) {
                p.setStyle(Paint.Style.STROKE);
                p.setStrokeWidth(dp(1));
                p.setColor(Color.rgb(242, 220, 149));
                c.drawPath(path, p);
            } else {
                p.setStyle(Paint.Style.STROKE);
                p.setStrokeWidth(dp(4));
                p.setColor(ACCENT);
                c.drawLine(w - s, 0, w - 2 * s, h, p);
            }
            super.onDraw(c);
        }
    }

    final class ChannelTab extends View {
        private final String label;
        private boolean selected;
        ChannelTab(String label, boolean selected) {
            super(Launcher.this);
            this.label = label;
            this.selected = selected;
            setClickable(true);
            setContentDescription(label);
        }
        void setSelectedTab(boolean on) { selected = on; invalidate(); }
        @Override protected void onDraw(Canvas c) {
            float w = getWidth(), h = getHeight(), s = dp(8);
            Path path = new Path();
            path.moveTo(s, 0);
            path.lineTo(w, 0);
            path.lineTo(w - s, h);
            path.lineTo(0, h);
            path.close();
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            p.setStyle(Paint.Style.FILL);
            p.setColor(selected ? ACCENT : CHIP);
            c.drawPath(path, p);
            if (selected) {
                p.setStyle(Paint.Style.STROKE);
                p.setStrokeWidth(dp(1));
                p.setColor(Color.rgb(242, 220, 149));
                c.drawPath(path, p);
            }
            p.setStyle(Paint.Style.FILL);
            p.setTypeface(Typeface.create(Typeface.DEFAULT_BOLD, Typeface.ITALIC));
            p.setTextSize(13 * getResources().getDisplayMetrics().scaledDensity);
            p.setColor(selected ? Color.rgb(10, 11, 18) : Color.rgb(230, 231, 243));
            p.setTextAlign(Paint.Align.CENTER);
            Paint.FontMetrics fm = p.getFontMetrics();
            float ty = h / 2f - (fm.ascent + fm.descent) / 2f;
            c.drawText(label, w / 2f, ty, p);
        }
    }

    final class SlantTag extends View {
        private final String label;
        SlantTag(String label) {
            super(Launcher.this);
            this.label = label.toUpperCase(Locale.ROOT);
        }
        @Override protected void onMeasure(int wSpec, int hSpec) {
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            p.setTypeface(Typeface.create(Typeface.DEFAULT_BOLD, Typeface.ITALIC));
            p.setTextSize(10.5f * getResources().getDisplayMetrics().scaledDensity);
            int w = (int) p.measureText(label) + dp(24);
            setMeasuredDimension(w, dp(22));
        }
        @Override protected void onDraw(Canvas c) {
            float w = getWidth(), h = getHeight(), s = dp(5);
            Path path = new Path();
            path.moveTo(s, 0);
            path.lineTo(w, 0);
            path.lineTo(w - s, h);
            path.lineTo(0, h);
            path.close();
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            p.setStyle(Paint.Style.FILL);
            p.setColor(ACCENT);
            c.drawPath(path, p);
            p.setTypeface(Typeface.create(Typeface.DEFAULT_BOLD, Typeface.ITALIC));
            p.setTextSize(10.5f * getResources().getDisplayMetrics().scaledDensity);
            p.setColor(Color.rgb(10, 11, 18));
            p.setTextAlign(Paint.Align.CENTER);
            Paint.FontMetrics fm = p.getFontMetrics();
            c.drawText(label, w / 2f, h / 2f - (fm.ascent + fm.descent) / 2f, p);
        }
    }

    static final String[] RES_VALUES = {"480p", "540p", "600p", "720p", "1080p"};
    static final String[] RES_LABELS = {"480p", "540p", "600p", "720p", "1080p"};
    static final String[] SCENE_VALUES = {"0.5", "0.6", "0.75", "1.0"};
    static final String[] SCENE_LABELS = {"50%", "60%", "75%", "100%"};
    static final String DEFAULT_NEX_SERVER = "189.49.111.202:8080";
    static final String DEFAULT_NEX_NNCS = "189.49.111.202:10025";
    static final String APP_VERSION = "1.3.2";
    static final String GITHUB_LATEST_API =
            "https://api.github.com/repos/Israjdk/P4AU-CrossPlatform/releases/latest";
    boolean updateChecked = false, updateDownloading = false;

    final boolean es = isSpanish();
    final Map<String, String> config = new LinkedHashMap<>();
    final List<SwitchRow> switchRows = new ArrayList<>();
    boolean updatingUi = false;

    TextView status;
    Button play;
    TextView gameSummary, updateSummary, keysSummary, onlineSummary, localUsersSummary, accountSummary, perfNote, driverName;
    TextView cloudSummary, friendsSummary;
    Button cloudUploadBtn, cloudRestoreBtn;
    boolean cloudBusy = false, cloudMetaLoading = false;
    String lastCloudToken = null, lastFriendsToken = null;
    boolean friendsMetaLoading = false;
    AlertDialog friendsDialog;
    static final long USER_UID_HI = 0x4e58485553455231L;
    static final int MAX_LOCAL_USERS = 8;

    static final class LocalUser {
        long hi, lo;
        String uid, nick;
        String saveFolder() {
            return (hi == USER_UID_HI && lo == 1) ? "save" : "save_" + uid;
        }
    }
    Switch perfSwitch;
    LinearLayout sceneScaleBlock;
    View touchOptions;
    SeekBar touchOpacityBar;
    TextView touchOpacityValue;
    TextView ostSummary;

    public static boolean isSpanish() {
        return Locale.getDefault().getLanguage().equals("es");
    }

    String t(String spanish, String english) { return es ? spanish : english; }

    static File dataDir() { return new File(Environment.getExternalStorageDirectory(), DATA); }

    static final class Api30Helper {
        static boolean isExternalStorageManager() {
            return Environment.isExternalStorageManager();
        }
    }

    boolean hasAccess() {
        if (Build.VERSION.SDK_INT < 30) {
            return checkSelfPermission(android.Manifest.permission.WRITE_EXTERNAL_STORAGE) == android.content.pm.PackageManager.PERMISSION_GRANTED;
        }
        return Api30Helper.isExternalStorageManager();
    }

    SharedPreferences prefs() { return getSharedPreferences("game", MODE_PRIVATE); }
    String gameUri() { return prefs().getString("uri", null); }
    String gameName() { return prefs().getString("name", ""); }
    String updateUri() { return prefs().getString("update_uri", null); }
    String updateName() { return prefs().getString("update_name", ""); }
    String importKey() { return gameName() + "|" + updateName(); }

    static File keysFile(Context c, String name) { return new File(new File(c.getFilesDir(), "keys"), name); }
    boolean hasKeys() { return keysFile(this, "prod.keys").length() > 0; }

    boolean readableUri(String uri) {
        if (uri == null) return false;
        try (ParcelFileDescriptor f = getContentResolver().openFileDescriptor(Uri.parse(uri), "r")) {
            return f != null;
        } catch (Exception e) {
            return false;
        }
    }

    boolean gameReadable() { return readableUri(gameUri()); }
    boolean updateReadable() { return readableUri(updateUri()); }

    boolean prepared() {
        File note = new File(dataDir(), "spirv/import.txt");
        if (!note.canRead()) return false;
        try (BufferedReader r = new BufferedReader(new FileReader(note))) {
            return importKey().equals(r.readLine());
        } catch (Exception e) {
            return false;
        }
    }

    boolean hasFolderData() {
        return new File(dataDir(), "exefs/main").canRead() && new File(dataDir(), "exefs/sdk").canRead();
    }

    boolean hasData() {
        return hasFolderData() || (gameUri() != null && gameReadable());
    }

    void pick(int request, String type, boolean multiple) {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType(type);
        if (multiple) i.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
        startActivityForResult(i, request);
    }

    void prepare() {
        if (updateUri() == null || gameUri() == null) return;
        Intent i = new Intent(this, ImportActivity.class);
        i.putExtra(ImportActivity.EXTRA_URI, gameUri());
        i.putExtra(ImportActivity.EXTRA_NAME, gameName());
        i.putExtra(ImportActivity.EXTRA_UPDATE_URI, updateUri());
        i.putExtra(ImportActivity.EXTRA_UPDATE_NAME, updateName());
        startActivityForResult(i, PREPARE);
    }

    boolean openGameForRuntime() {
        try {
            if (updateUri() == null) return false;
            ParcelFileDescriptor f = getContentResolver().openFileDescriptor(Uri.parse(gameUri()), "r");
            ParcelFileDescriptor uf = getContentResolver().openFileDescriptor(Uri.parse(updateUri()), "r");
            if (f == null || uf == null) {
                if (f != null) f.close();
                if (uf != null) uf.close();
                return false;
            }
            Os.setenv("NX_GAME_FD", String.valueOf(f.detachFd()), true);
            Os.setenv("NX_GAME_NAME", gameName(), true);
            Os.setenv("NX_UPDATE_FD", String.valueOf(uf.detachFd()), true);
            Os.setenv("NX_UPDATE_NAME", updateName(), true);
            Os.setenv("NX_KEYS", keysFile(this, "prod.keys").getPath(), true);
            File tk = keysFile(this, "title.keys");
            if (tk.exists()) Os.setenv("NX_TITLE_KEYS", tk.getPath(), true);
            return true;
        } catch (Exception e) {
            return false;
        }
    }

    // Stable per-installation generic NEX PID (62 random bits + 0x4000...): generated once with SecureRandom and
    // stored in prefs. The server replaces a connection with the same PID, so every device needs its own PID.
    String localPid() {
        String pid = prefs().getString("local_pid", "").trim();
        if (!pid.isEmpty()) return pid;
        long value = 0x4000000000000000L;
        try {
            byte[] b = new byte[8];
            new java.security.SecureRandom().nextBytes(b);
            long v = 0;
            for (int i = 0; i < 8; i++) v = (v << 8) | (b[i] & 0xffL);
            value |= (v & 0x3fffffffffffffffL);
        } catch (Exception e) {
            value |= ((long) (Math.random() * (1L << 62))) & 0x3fffffffffffffffL;
        }
        pid = String.valueOf(value);
        prefs().edit().putString("local_pid", pid).apply();
        return pid;
    }

    void ensureOnlineDefaults() {
        SharedPreferences p = prefs();
        SharedPreferences.Editor ed = p.edit();
        boolean changed = false;
        if (!p.contains("nex_server")) { ed.putString("nex_server", DEFAULT_NEX_SERVER); changed = true; }
        if (!p.contains("nex_nncs1")) { ed.putString("nex_nncs1", DEFAULT_NEX_NNCS); changed = true; }
        if (!p.contains("nex_nncs2")) { ed.putString("nex_nncs2", DEFAULT_NEX_NNCS); changed = true; }
        if (changed) ed.apply();
    }

    // Private/dedicated NEX server for the game's own online (RED menu): NX_NET_DNS points the game's nsd lookups at
    // the server and its two NNCS NAT-check addresses. Empty: left unset, so offline modes are unaffected.
    static String truncateUtf8(String s, int maxBytes) {
        byte[] b = s.getBytes(StandardCharsets.UTF_8);
        if (b.length <= maxBytes) return s;
        int cut = maxBytes;
        while (cut > 0 && (b[cut] & 0xC0) == 0x80) cut--;
        return new String(b, 0, cut, StandardCharsets.UTF_8);
    }

    static String formatLocalUid(long hi, long lo) {
        return String.format(Locale.ROOT, "%016x%016x", hi, lo);
    }

    List<LocalUser> readLocalUsers() {
        List<LocalUser> out = new ArrayList<>();
        File f = new File(dataDir(), "users.txt");
        try (BufferedReader r = new BufferedReader(new InputStreamReader(new java.io.FileInputStream(f), StandardCharsets.UTF_8))) {
            String line;
            while ((line = r.readLine()) != null && out.size() < MAX_LOCAL_USERS) {
                if (line.length() < 33 || line.charAt(32) != ' ') continue;
                String uid = line.substring(0, 32);
                long hi, lo;
                try {
                    hi = Long.parseUnsignedLong(uid.substring(0, 16), 16);
                    lo = Long.parseUnsignedLong(uid.substring(16, 32), 16);
                } catch (Exception e) {
                    continue;
                }
                if (hi == 0 && lo == 0) continue;
                String nick = truncateUtf8(line.substring(33), 31);
                if (nick.isEmpty()) continue;
                LocalUser u = new LocalUser();
                u.hi = hi;
                u.lo = lo;
                u.uid = uid.toLowerCase(Locale.ROOT);
                u.nick = nick;
                out.add(u);
            }
        } catch (Exception ignored) {
        }
        return out;
    }

    boolean writeLocalUsers(List<LocalUser> users) {
        try {
            File dir = dataDir();
            if (!dir.isDirectory() && !dir.mkdirs()) return false;
            File target = new File(dir, "users.txt");
            File tmp = new File(dir, "users.txt.tmp");
            try (OutputStreamWriter w = new OutputStreamWriter(new FileOutputStream(tmp), StandardCharsets.UTF_8)) {
                for (LocalUser u : users) w.write(u.uid + " " + u.nick + "\n");
            }
            if (target.exists()) target.delete();
            if (!tmp.renameTo(target)) {
                try (OutputStreamWriter w = new OutputStreamWriter(new FileOutputStream(target), StandardCharsets.UTF_8)) {
                    for (LocalUser u : users) w.write(u.uid + " " + u.nick + "\n");
                }
                tmp.delete();
            }
            return true;
        } catch (Exception e) {
            return false;
        }
    }

    int selectedLocalUserIndex(List<LocalUser> users) {
        if (users.isEmpty()) return 0;
        String want = prefs().getString("nex_local_user_uid", "").trim();
        for (int i = 0; i < users.size(); i++)
            if (users.get(i).uid.equalsIgnoreCase(want)) return i;
        return 0;
    }

    String addLocalUser(String rawName) {
        String name = rawName == null ? "" : rawName.trim();
        if (name.isEmpty()) return t("El nombre no puede estar vacío.", "Name cannot be empty.");
        for (int i = 0; i < name.length(); i++) {
            char c = name.charAt(i);
            if (c < 32 || c == 127) return t("El nombre contiene caracteres no válidos.", "Name contains invalid characters.");
        }
        if (name.getBytes(StandardCharsets.UTF_8).length > 31)
            return t("El nombre es demasiado largo (máx. 31 caracteres).", "Name is too long (max 31 characters).");
        List<LocalUser> users = readLocalUsers();
        if (users.size() >= MAX_LOCAL_USERS)
            return t("Ya hay 8 usuarios locales (máximo).", "There are already 8 local users (maximum).");
        for (LocalUser u : users)
            if (u.nick.equalsIgnoreCase(name)) return t("Ya existe un usuario con ese nombre.", "A user with that name already exists.");
        long lo = 1;
        for (LocalUser u : users) {
            if (Long.compareUnsigned(u.lo, lo) >= 0) {
                if (u.lo == -1L) return t("No quedan identificadores disponibles.", "No user identifiers left.");
                lo = u.lo + 1;
            }
        }
        LocalUser nu = new LocalUser();
        nu.hi = USER_UID_HI;
        nu.lo = lo;
        nu.uid = formatLocalUid(nu.hi, nu.lo);
        nu.nick = name;
        users.add(nu);
        if (!writeLocalUsers(users)) return t("No se pudo guardar users.txt.", "Could not save users.txt.");
        prefs().edit().putString("nex_local_user_uid", nu.uid).apply();
        return null;
    }

    void deleteTree(File f) {
        if (f == null || !f.exists()) return;
        File[] kids = f.listFiles();
        if (kids != null) for (File k : kids) deleteTree(k);
        f.delete();
    }

    String deleteLocalUser(String uid) {
        List<LocalUser> users = readLocalUsers();
        LocalUser removed = null;
        for (int i = 0; i < users.size(); i++) {
            if (users.get(i).uid.equalsIgnoreCase(uid)) {
                removed = users.remove(i);
                break;
            }
        }
        if (removed == null) return t("Usuario no encontrado.", "User not found.");
        if (!writeLocalUsers(users)) return t("No se pudo guardar users.txt.", "Could not save users.txt.");
        try {
            File base = new File(dataDir(), "user");
            File target = new File(base, removed.saveFolder());
            if (target.getCanonicalPath().startsWith(base.getCanonicalPath() + File.separator)) deleteTree(target);
        } catch (Exception ignored) {
        }
        if (uid.equalsIgnoreCase(prefs().getString("nex_local_user_uid", ""))) {
            SharedPreferences.Editor ed = prefs().edit();
            if (!users.isEmpty()) ed.putString("nex_local_user_uid", users.get(0).uid);
            else ed.remove("nex_local_user_uid");
            ed.apply();
        }
        return null;
    }

    void setOnlineEnv() {
        String server = prefs().getString("nex_server", DEFAULT_NEX_SERVER).trim();
        String nncs1 = prefs().getString("nex_nncs1", "").trim();
        String nncs2 = prefs().getString("nex_nncs2", "").trim();
        String accountPid = prefs().getString("nex_account_pid", "").trim();
        String accountToken = prefs().getString("nex_account_token", "").trim();
        String manualPid = prefs().getString("nex_pid", "").trim();
        try {
            List<LocalUser> localUsers = readLocalUsers();
            if (!localUsers.isEmpty())
                Os.setenv("NX_USER", String.valueOf(selectedLocalUserIndex(localUsers) + 1), true);
            else
                Os.unsetenv("NX_USER");
            if (!server.isEmpty()) {
                // NNCS probes go to the fixed UDP NAT-check port 10025, not to the NEX TCP port (8443/8080).
                String host = server;
                int colon = host.lastIndexOf(':');
                if (colon > 0) host = host.substring(0, colon);
                if (nncs1.isEmpty()) nncs1 = host + ":10025";
                if (nncs2.isEmpty()) nncs2 = nncs1;
                Os.setenv("NX_NET_DNS", "nncs1-%.n.n.srv.nintendo.net=" + nncs1
                        + ",nncs2-%.n.n.srv.nintendo.net=" + nncs2 + ",*=" + server, true);
                String pid = !accountPid.isEmpty() ? accountPid : (!manualPid.isEmpty() ? manualPid : localPid());
                Os.setenv("NX_NEX_PID", pid, true);
                if (!accountToken.isEmpty()) Os.setenv("NX_NEX_TOKEN", accountToken, true);
                else Os.unsetenv("NX_NEX_TOKEN");
            } else {
                Os.unsetenv("NX_NET_DNS");
                Os.unsetenv("NX_NEX_PID");
                Os.unsetenv("NX_NEX_TOKEN");
            }
        } catch (Exception ignored) {
        }
    }

    String[] accountHttp(String op, String username, String password, String nickname, boolean remember) {
        String server = prefs().getString("nex_server", DEFAULT_NEX_SERVER).trim();
        if (server.isEmpty()) return new String[]{"0", t("Configura primero el servidor NEX.", "Configure the NEX server first.")};
        String base = server.startsWith("http://") || server.startsWith("https://") ? server : "http://" + server;
        if (base.endsWith("/")) base = base.substring(0, base.length() - 1);
        String token = prefs().getString("nex_account_token", "").trim();
        HttpURLConnection conn = null;
        try {
            String path;
            String payload;
            if ("logout".equals(op)) {
                path = "/api/account/logout";
                payload = "{}";
            } else if ("register".equals(op)) {
                path = "/api/account/register";
                JSONObject p = new JSONObject();
                p.put("username", username);
                p.put("password", password);
                p.put("nickname", nickname.isEmpty() ? username : nickname);
                payload = p.toString();
            } else {
                path = "/api/account/login";
                JSONObject p = new JSONObject();
                p.put("username", username);
                p.put("password", password);
                payload = p.toString();
            }
            URL url = new URL(base + path);
            conn = (HttpURLConnection) url.openConnection();
            conn.setRequestMethod("POST");
            conn.setConnectTimeout(6000);
            conn.setReadTimeout(6000);
            conn.setDoOutput(true);
            conn.setRequestProperty("Content-Type", "application/json");
            conn.setRequestProperty("Accept", "application/json");
            if ("logout".equals(op) && !token.isEmpty()) conn.setRequestProperty("Authorization", "Bearer " + token);
            try (OutputStream os = conn.getOutputStream()) {
                os.write(payload.getBytes("UTF-8"));
            }
            int code = conn.getResponseCode();
            InputStream in = (code >= 200 && code < 300) ? conn.getInputStream() : conn.getErrorStream();
            StringBuilder sb = new StringBuilder();
            if (in != null) {
                try (BufferedReader br = new BufferedReader(new InputStreamReader(in, "UTF-8"))) {
                    String line;
                    while ((line = br.readLine()) != null) sb.append(line);
                }
            }
            JSONObject obj = new JSONObject(sb.length() > 0 ? sb.toString() : "{}");
            boolean ok = code >= 200 && code < 300 && obj.optBoolean("ok", false);
            if (!ok) {
                String err = obj.optString("error", "HTTP " + code);
                return new String[]{"0", err};
            }
            if ("logout".equals(op)) {
                prefs().edit()
                        .remove("nex_account_pid")
                        .remove("nex_account_token")
                        .remove("nex_account_username")
                        .remove("nex_account_nickname")
                        .remove("nex_account_remember")
                        .remove("nex_account_saved_password")
                        .apply();
                return new String[]{"1", t("Sesión cerrada.", "Signed out.")};
            }
            String pid = obj.optString("pid", "");
            String newToken = obj.optString("token", "");
            if (pid.isEmpty() || newToken.isEmpty()) return new String[]{"0", t("Respuesta inválida del servidor", "Invalid server response")};
            String nick = obj.optString("nickname", nickname.isEmpty() ? username : nickname);
            String uname = obj.optString("username", username);
            SharedPreferences.Editor ed = prefs().edit()
                    .putString("nex_account_pid", pid)
                    .putString("nex_account_token", newToken)
                    .putString("nex_account_username", uname)
                    .putString("nex_account_nickname", nick)
                    .remove("nex_pid");
            ed.putBoolean("nex_account_remember", remember);
            if (remember) ed.putString("nex_account_saved_password", password);
            else ed.remove("nex_account_saved_password");
            ed.apply();
            String msg = ("register".equals(op) ? t("Cuenta creada e iniciada: ", "Account created and signed in: ")
                    : t("Sesión iniciada: ", "Signed in: ")) + nick + " · PID " + pid;
            return new String[]{"1", msg};
        } catch (Exception e) {
            return new String[]{"0", t("Error de red: ", "Network error: ") + e.getMessage()};
        } finally {
            if (conn != null) conn.disconnect();
        }
    }

    String accountMe(String token) {
        String server = prefs().getString("nex_server", DEFAULT_NEX_SERVER).trim();
        if (server.isEmpty() || token.isEmpty()) return "expired";
        String base = server.startsWith("http://") || server.startsWith("https://") ? server : "http://" + server;
        if (base.endsWith("/")) base = base.substring(0, base.length() - 1);
        HttpURLConnection conn = null;
        try {
            URL url = new URL(base + "/api/account/me");
            conn = (HttpURLConnection) url.openConnection();
            conn.setRequestMethod("GET");
            conn.setConnectTimeout(5000);
            conn.setReadTimeout(5000);
            conn.setRequestProperty("Accept", "application/json");
            conn.setRequestProperty("Authorization", "Bearer " + token);
            int code = conn.getResponseCode();
            if (code == 200) return "ok";
            if (code == 401) return "expired";
            return "error";
        } catch (Exception e) {
            return "error";
        } finally {
            if (conn != null) conn.disconnect();
        }
    }

    // If the player enabled "remember username and password", renew the session locally without asking again.
    void autoLoginRememberedAsync() {
        final SharedPreferences p = prefs();
        if (!p.getBoolean("nex_account_remember", false)) return;
        final String username = p.getString("nex_account_username", "").trim();
        final String password = p.getString("nex_account_saved_password", "");
        if (username.isEmpty() || password.isEmpty()) return;
        new Thread(new Runnable() {
            @Override public void run() {
                String token = p.getString("nex_account_token", "").trim();
                boolean needLogin = true;
                if (!token.isEmpty()) {
                    String st = accountMe(token);
                    if ("ok".equals(st)) needLogin = false;
                    else if ("error".equals(st)) return; // offline: keep the current session/token
                }
                if (needLogin) {
                    String[] res = accountHttp("login", username, password, "", true);
                    if (!"1".equals(res[0])) return;
                }
                runOnUiThread(new Runnable() {
                    @Override public void run() { syncUi(); }
                });
            }
        }).start();
    }

    EditText formInput(String hint, String value) {
        EditText e = new EditText(this);
        e.setSingleLine(true);
        e.setTextSize(15);
        e.setHint(hint);
        if (value != null && !value.isEmpty()) e.setText(value);
        return e;
    }

    ScrollView formScroll(LinearLayout box) {
        ScrollView sc = new ScrollView(this);
        sc.setFillViewport(true);
        sc.addView(box, new ScrollView.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return sc;
    }

    void addFormField(LinearLayout parent, String label, View field) {
        TextView l = labelView(label, 13, MUTED);
        l.setPadding(0, dp(8), 0, 0);
        parent.addView(l);
        parent.addView(field, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
    }

    void showFormDialog(AlertDialog dialog) {
        dialog.show();
        if (dialog.getWindow() != null) {
            dialog.getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE);
        }
    }

    void configureUsers() {
        if (!hasAccess()) { askAccess(); return; }
        final AlertDialog[] holder = new AlertDialog[1];
        final LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(18), dp(6), dp(18), dp(6));
        final TextView info = labelView("", 13, TEXT);
        info.setPadding(0, 0, 0, dp(4));
        final List<LocalUser> users = readLocalUsers();
        final int active = selectedLocalUserIndex(users);
        if (users.isEmpty()) {
            info.setText(t("No hay perfiles locales. Añade uno con un nombre único para este dispositivo.",
                    "No local profiles. Add one with a unique name for this device."));
        } else {
            info.setText(t("Perfil activo: ", "Active profile: ") + users.get(active).nick + " · " + (active + 1) + "/" + users.size());
        }
        box.addView(info);
        TextView note = labelView(t("Cada perfil guarda su propia partida. Máximo 8; eliminar un perfil borra también su guardado.",
                        "Each profile keeps its own save. Max 8; deleting a profile also removes its save data."),
                12, MUTED);
        note.setPadding(0, 0, 0, dp(6));
        box.addView(note);
        for (int i = 0; i < users.size(); i++) {
            final LocalUser u = users.get(i);
            final boolean isActive = i == active;
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(0, dp(3), 0, dp(3));
            Button pick = button((isActive ? "✓ " : "") + (i + 1) + ". " + u.nick, isActive);
            pick.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View v) {
                    prefs().edit().putString("nex_local_user_uid", u.uid).apply();
                    syncUi();
                    if (holder[0] != null) holder[0].dismiss();
                    configureUsers();
                }
            });
            Button del = button(t("Eliminar", "Delete"), false);
            del.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View v) {
                    new AlertDialog.Builder(Launcher.this)
                            .setTitle(t("Eliminar usuario", "Delete user"))
                            .setMessage(t("¿Eliminar \"", "Delete \"") + u.nick
                                    + t("\"?\nTambién se borrará su partida guardada.", "\"?\nIts save data will also be deleted."))
                            .setPositiveButton(t("Eliminar", "Delete"), new DialogInterface.OnClickListener() {
                                @Override public void onClick(DialogInterface d, int w) {
                                    String err = deleteLocalUser(u.uid);
                                    if (err != null) Toast.makeText(Launcher.this, err, Toast.LENGTH_LONG).show();
                                    syncUi();
                                    if (holder[0] != null) holder[0].dismiss();
                                    configureUsers();
                                }
                            })
                            .setNegativeButton(t("Cancelar", "Cancel"), null)
                            .show();
                }
            });
            row.addView(pick, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
            LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            dlp.setMargins(dp(6), 0, 0, 0);
            row.addView(del, dlp);
            box.addView(row);
        }
        final EditText nameInput = formInput(t("Nombre del nuevo usuario", "New user name"), "");
        addFormField(box, t("Añadir usuario", "Add user"), nameInput);
        Button add = button(t("Añadir usuario", "Add user"), true);
        add.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                String err = addLocalUser(nameInput.getText().toString());
                if (err != null) { info.setText(err); return; }
                syncUi();
                if (holder[0] != null) holder[0].dismiss();
                configureUsers();
            }
        });
        box.addView(add);
        final AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(t("Usuarios locales", "Local users"))
                .setView(formScroll(box))
                .setNegativeButton(t("Cerrar", "Close"), null)
                .create();
        holder[0] = dialog;
        showFormDialog(dialog);
    }

    void configureAccount() {
        final LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(18), dp(6), dp(18), dp(6));
        final TextView info = labelView("", 13, TEXT);
        info.setPadding(0, 0, 0, dp(4));
        String accPid = prefs().getString("nex_account_pid", "").trim();
        String accNick = prefs().getString("nex_account_nickname", "").trim();
        if (accPid.isEmpty()) {
            info.setText(t("Sin cuenta iniciada. Se usará el PID genérico local.", "Not signed in. The local generic PID will be used."));
        } else {
            info.setText(t("Conectado como ", "Signed in as ") + accNick + " · PID " + accPid);
        }
        box.addView(info);
        TextView note = labelView(t("Opcional. Guarda el token de sesión para usar tu PID genérico de cuenta. Si activas Recordar, también guarda usuario y contraseña en este dispositivo.",
                        "Optional. Stores the session token to use your account's generic PID. With Remember enabled it also keeps your username and password on this device."),
                12, MUTED);
        note.setPadding(0, 0, 0, dp(2));
        box.addView(note);
        final boolean savedRemember = prefs().getBoolean("nex_account_remember", false);
        String savedUser = prefs().getString("nex_account_username", "");
        String savedPass = savedRemember ? prefs().getString("nex_account_saved_password", "") : "";
        final EditText user = formInput(t("usuario", "username"), savedUser);
        addFormField(box, t("Usuario", "Username"), user);
        final EditText pass = formInput(t("contraseña", "password"), savedPass);
        pass.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        addFormField(box, t("Contraseña", "Password"), pass);
        final EditText nick = formInput(t("nickname (solo al crear cuenta)", "nickname (register only)"), "");
        addFormField(box, t("Nickname", "Nickname"), nick);
        final CheckBox remember = new CheckBox(this);
        remember.setText(t("Recordar usuario y contraseña en este dispositivo", "Remember username and password on this device"));
        remember.setTextColor(TEXT);
        remember.setTextSize(android.util.TypedValue.COMPLEX_UNIT_PX, dp(13));
        remember.setChecked(savedRemember);
        remember.setPadding(0, dp(8), 0, dp(2));
        remember.setOnCheckedChangeListener(new CompoundButton.OnCheckedChangeListener() {
            @Override public void onCheckedChanged(CompoundButton b, boolean checked) {
                SharedPreferences.Editor ed = prefs().edit().putBoolean("nex_account_remember", checked);
                if (!checked) ed.remove("nex_account_saved_password");
                ed.apply();
            }
        });
        box.addView(remember);
        final Button login = button(t("Iniciar sesión", "Sign in"), true);
        final Button register = button(t("Crear cuenta", "Create account"), false);
        final Button logout = button(t("Cerrar sesión", "Sign out"), false);
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setPadding(0, dp(12), 0, 0);
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1);
        blp.setMargins(dp(2), 0, dp(2), 0);
        row.addView(login, blp);
        row.addView(register, blp);
        row.addView(logout, blp);
        box.addView(row);
        final AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(t("Cuenta del servidor", "Server account"))
                .setView(formScroll(box))
                .setNegativeButton(t("Cerrar", "Close"), null)
                .create();
        View.OnClickListener click = new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                final String op = (v == login) ? "login" : (v == register ? "register" : "logout");
                final String u = user.getText().toString().trim();
                final String p = pass.getText().toString();
                final String n = nick.getText().toString().trim();
                final boolean rememberCreds = remember.isChecked();
                if (!"logout".equals(op) && (u.isEmpty() || p.isEmpty())) {
                    info.setText(t("Usuario y contraseña son obligatorios.", "Username and password are required."));
                    return;
                }
                login.setEnabled(false); register.setEnabled(false); logout.setEnabled(false);
                info.setText(t("Conectando con el servidor…", "Connecting to the server…"));
                new Thread(new Runnable() {
                    @Override public void run() {
                        final String[] res = accountHttp(op, u, p, n, rememberCreds);
                        runOnUiThread(new Runnable() {
                            @Override public void run() {
                                login.setEnabled(true); register.setEnabled(true); logout.setEnabled(true);
                                info.setText(res[1]);
                                if ("1".equals(res[0])) {
                                    if ("logout".equals(op)) {
                                        remember.setChecked(false);
                                        user.setText("");
                                        pass.setText("");
                                    } else if (!rememberCreds) {
                                        pass.setText("");
                                    }
                                    syncUi();
                                    Toast.makeText(Launcher.this, res[1], Toast.LENGTH_SHORT).show();
                                }
                            }
                        });
                    }
                }).start();
            }
        };
        login.setOnClickListener(click);
        register.setOnClickListener(click);
        logout.setOnClickListener(click);
        showFormDialog(dialog);
    }

    void configureOnline() {
        final LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(18), dp(6), dp(18), dp(6));
        TextView note = labelView(t("Déjalo vacío para jugar solo offline. Sin PID de cuenta se genera automáticamente un "
                        + "PID genérico aleatorio único para este dispositivo; así PC y teléfono no se expulsan entre sí.",
                        "Leave empty to play offline only. With no account PID, a unique random generic PID is "
                                + "generated automatically for this device so PC and phone do not kick each other."),
                12, MUTED);
        note.setPadding(0, 0, 0, dp(2));
        box.addView(note);
        final EditText server = formInput(DEFAULT_NEX_SERVER,
                prefs().getString("nex_server", DEFAULT_NEX_SERVER));
        addFormField(box, t("Servidor NEX (ip:puerto)", "NEX server (ip:port)"), server);
        final EditText n1 = formInput(DEFAULT_NEX_NNCS,
                prefs().getString("nex_nncs1", DEFAULT_NEX_NNCS));
        final EditText n2 = formInput(DEFAULT_NEX_NNCS,
                prefs().getString("nex_nncs2", DEFAULT_NEX_NNCS));
        LinearLayout nncsRow = new LinearLayout(this);
        nncsRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout col1 = new LinearLayout(this);
        col1.setOrientation(LinearLayout.VERTICAL);
        addFormField(col1, t("NNCS 1 (ip:puerto)", "NNCS 1 (ip:port)"), n1);
        LinearLayout col2 = new LinearLayout(this);
        col2.setOrientation(LinearLayout.VERTICAL);
        addFormField(col2, t("NNCS 2 (ip:puerto)", "NNCS 2 (ip:port)"), n2);
        LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1);
        clp.setMargins(0, 0, dp(6), 0);
        nncsRow.addView(col1, clp);
        LinearLayout.LayoutParams clp2 = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1);
        clp2.setMargins(dp(6), 0, 0, 0);
        nncsRow.addView(col2, clp2);
        box.addView(nncsRow);
        final EditText pid = formInput(t("opcional (normalmente vacío)", "optional (normally empty)"),
                prefs().getString("nex_pid", ""));
        addFormField(box, t("PID manual (avanzado)", "Manual PID (advanced)"), pid);
        final AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(t("Online privado (servidor NEX)", "Private online (NEX server)"))
                .setView(formScroll(box))
                .setPositiveButton(t("Guardar", "Save"), new DialogInterface.OnClickListener() {
                    @Override
                    public void onClick(DialogInterface d, int w) {
                        prefs().edit()
                                .putString("nex_server", server.getText().toString().trim())
                                .putString("nex_nncs1", n1.getText().toString().trim())
                                .putString("nex_nncs2", n2.getText().toString().trim())
                                .putString("nex_pid", pid.getText().toString().trim())
                                .apply();
                        syncUi();
                        Toast.makeText(Launcher.this, t("Servidor online guardado", "Online server saved"),
                                Toast.LENGTH_SHORT).show();
                    }
                })
                .setNegativeButton(t("Cancelar", "Cancel"), null)
                .create();
        showFormDialog(dialog);
    }

    void onGamePicked(Uri uri) {
        try {
            getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (Exception ignored) {
        }
        String name = displayName(uri);
        prefs().edit().putString("uri", uri.toString()).putString("name", name).apply();
        refresh();
        if (updateUri() == null || !updateReadable()) pick(PICK_UPDATE, "*/*", false);
        else if (hasKeys() && !prepared()) prepare();
    }

    void onUpdatePicked(Uri uri) {
        try {
            getContentResolver().takePersistableUriPermission(uri, Intent.FLAG_GRANT_READ_URI_PERMISSION);
        } catch (Exception ignored) {
        }
        String name = displayName(uri);
        prefs().edit().putString("update_uri", uri.toString()).putString("update_name", name).apply();
        refresh();
        if (gameUri() == null) pick(PICK_GAME, "*/*", false);
        else if (hasKeys() && !prepared()) prepare();
    }

    // A home screen shortcut with the player's picture (cropped to a square; an adaptive icon, so the home screen gives
    // it its own shape).
    void onIconPicked(Uri uri) {
        try {
            Bitmap src;
            try (InputStream in = getContentResolver().openInputStream(uri)) {
                src = BitmapFactory.decodeStream(in);
            }
            if (src == null) throw new IllegalArgumentException("not a picture");
            int side = Math.min(src.getWidth(), src.getHeight());
            Bitmap square = Bitmap.createBitmap(src, (src.getWidth() - side) / 2, (src.getHeight() - side) / 2, side, side);
            Bitmap icon = Bitmap.createScaledBitmap(square, 432, 432, true);
            ShortcutManager sm = getSystemService(ShortcutManager.class);
            if (sm == null || !sm.isRequestPinShortcutSupported()) {
                tell(t("Icono", "Icon"), t("Tu pantalla de inicio no admite accesos directos.",
                        "Your home screen does not support shortcuts."));
                return;
            }
            Intent launch = new Intent(this, Launcher.class).setAction(Intent.ACTION_MAIN);
            ShortcutInfo info = new ShortcutInfo.Builder(this, "picture_" + System.currentTimeMillis())
                    .setShortLabel("P4AU").setLongLabel("Persona 4 Arena Ultimax").setIcon(Icon.createWithAdaptiveBitmap(icon))
                    .setIntent(launch).build();
            sm.requestPinShortcut(info, null);
            tell(t("Icono", "Icon"), t("Acepta el aviso para poner el acceso directo con tu imagen en la pantalla de inicio. "
                            + "El icono del cajón de apps no cambia: Android no deja que una app cambie el suyo.",
                    "Accept the prompt to put the shortcut with your picture on the home screen. The icon in the app "
                            + "drawer stays: Android does not let an app change its own."));
        } catch (Exception e) {
            tell(t("Icono", "Icon"), t("No se pudo usar esa imagen.", "That picture could not be used."));
        }
    }

    static String safeOstName(String raw) {
        String name = raw == null ? "" : raw;
        int slash = Math.max(name.lastIndexOf('/'), name.lastIndexOf('\\'));
        if (slash >= 0) name = name.substring(slash + 1);
        name = name.replaceAll("[\\\\/:*?\"<>|\\x00-\\x1f]", "_").trim();
        if (name.startsWith(".")) name = "_" + name;
        return name;
    }

    // Copies the picked MP3/WAV/HCA files into <data>/custom_ost and enables the custom OST option. The original game
    // BGM files are never touched; runtime/src/custom_ost.cpp only overrides playback while this option is on.
    void onOstPicked(Intent data) {
        File dir = new File(dataDir(), "custom_ost");
        if (!dir.isDirectory() && !dir.mkdirs()) {
            tell(t("OST personalizado", "Custom OST"), t("No se pudo crear la carpeta custom_ost.",
                    "Could not create the custom_ost folder."));
            return;
        }
        List<Uri> uris = new ArrayList<>();
        if (data.getClipData() != null) {
            for (int k = 0; k < data.getClipData().getItemCount(); k++)
                uris.add(data.getClipData().getItemAt(k).getUri());
        } else if (data.getData() != null) {
            uris.add(data.getData());
        }
        int copied = 0, skipped = 0;
        for (Uri uri : uris) {
            String name = safeOstName(displayName(uri));
            String lower = name.toLowerCase(Locale.ROOT);
            if (!lower.endsWith(".mp3") && !lower.endsWith(".wav") && !lower.endsWith(".hca")) {
                skipped++;
                continue;
            }
            try (InputStream in = getContentResolver().openInputStream(uri);
                 OutputStream out = new FileOutputStream(new File(dir, name))) {
                if (in == null) throw new IllegalArgumentException("unreadable");
                byte[] buf = new byte[16384];
                int n;
                while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
                copied++;
            } catch (Exception e) {
                skipped++;
            }
        }
        if (copied > 0) {
            config.put("NX_OST_ENABLED", "1");
            save();
            syncUi();
            Toast.makeText(this, t(copied + " pista(s) añadida(s) al OST", copied + " track(s) added to the OST"),
                    Toast.LENGTH_SHORT).show();
        } else {
            tell(t("OST personalizado", "Custom OST"),
                    t("No se pudo añadir ninguna pista. Usa archivos .mp3, .wav o .hca.",
                            "No track could be added. Use .mp3, .wav or .hca files."));
        }
        if (skipped > 0 && copied > 0)
            Toast.makeText(this, t(skipped + " archivo(s) omitido(s) (solo .mp3/.wav/.hca)",
                    skipped + " file(s) skipped (only .mp3/.wav/.hca)"), Toast.LENGTH_SHORT).show();
    }

    void deleteOstTree(File f) {
        if (f == null || !f.exists()) return;
        if (f.isDirectory()) {
            File[] kids = f.listFiles();
            if (kids != null) for (File k : kids) deleteOstTree(k);
        }
        f.delete();
    }

    void confirmClearOst() {
        new AlertDialog.Builder(this)
                .setTitle(t("Vaciar OST personalizado", "Clear custom OST"))
                .setMessage(t("¿Borrar los MP3/WAV/HCA de custom_ost? Los BGM originales del juego no se tocan.",
                        "Delete the MP3/WAV/HCA files in custom_ost? Original game BGM files are not touched."))
                .setPositiveButton(t("Vaciar", "Clear"), new DialogInterface.OnClickListener() {
                    @Override public void onClick(DialogInterface d, int w) {
                        File dir = new File(dataDir(), "custom_ost");
                        File[] files = dir.listFiles();
                        if (files != null) for (File f : files) deleteOstTree(f);
                        config.put("NX_OST_ENABLED", "0");
                        save();
                        syncUi();
                        Toast.makeText(Launcher.this, t("OST vaciado", "OST cleared"), Toast.LENGTH_SHORT).show();
                    }
                })
                .setNegativeButton(t("Cancelar", "Cancel"), null)
                .show();
    }

    void onKeysPicked(Intent data) {
        File dir = new File(getFilesDir(), "keys");
        if (!dir.exists()) dir.mkdirs();
        List<Uri> uris = new ArrayList<>();
        if (data.getClipData() != null) {
            for (int k = 0; k < data.getClipData().getItemCount(); k++)
                uris.add(data.getClipData().getItemAt(k).getUri());
        } else if (data.getData() != null) {
            uris.add(data.getData());
        }
        boolean prod = false;
        for (Uri u : uris) {
            String n = displayName(u).toLowerCase(Locale.ROOT);
            String target = n.contains("title") ? "title.keys" : "prod.keys";
            if (target.equals("prod.keys")) prod = true;
            try (InputStream in = getContentResolver().openInputStream(u);
                 OutputStream out = new FileOutputStream(new File(dir, target))) {
                if (in != null) {
                    byte[] buf = new byte[8192];
                    int r;
                    while ((r = in.read(buf)) > 0) out.write(buf, 0, r);
                }
            } catch (Exception ignored) {
            }
        }
        if (!prod && !hasKeys()) {
            tell(t("Claves no válidas", "Not a keys file"),
                    t("Ese archivo no tiene las claves. Elige el prod.keys de tu consola.",
                            "That file has no keys. Choose your console's prod.keys."));
        } else {
            Toast.makeText(this, t("Claves guardadas", "Keys saved"), Toast.LENGTH_SHORT).show();
            refresh();
            if (gameUri() != null && updateUri() != null && !prepared()) prepare();
        }
    }

    // ---- custom GPU driver ------------------------------------------------------------------------------------
    File driverDir() {
        File d = new File(getFilesDir(), "gpu_driver");
        if (!d.exists()) d.mkdirs();
        return d;
    }

    String activeDriver() {
        try (java.io.BufferedReader r = new java.io.BufferedReader(new FileReader(new File(driverDir(), "active.txt")))) {
            String line = r.readLine();
            return line == null ? "" : line.trim();
        } catch (Exception e) {
            return "";
        }
    }

    void showDriver() {
        if (driverName == null) return;
        String a = activeDriver();
        driverName.setText(a.isEmpty() ? t("Driver de GPU: del sistema", "GPU driver: system")
                : String.format(Locale.ROOT, t("Driver de GPU: %s", "GPU driver: %s"), a));
    }

    void removeDriver() {
        File[] files = driverDir().listFiles();
        if (files != null) for (File f : files) f.delete();
        showDriver();
        Toast.makeText(this, t("Driver del sistema activado", "System driver restored"), Toast.LENGTH_LONG).show();
    }

    static void copyDriverStream(InputStream in, File dest) throws java.io.IOException {
        try (OutputStream out = new FileOutputStream(dest)) {
            byte[] buf = new byte[65536];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
        }
    }

    void importDriver(Uri uri) {
        try {
            String picked = displayName(uri);
            File dir = driverDir();
            File[] old = dir.listFiles();
            if (old != null) for (File f : old) f.delete();
            String libName = null;
            if (picked.toLowerCase(Locale.ROOT).endsWith(".zip")) {
                String soEntry = null, wanted = null;
                try (java.util.zip.ZipInputStream zin = new java.util.zip.ZipInputStream(getContentResolver().openInputStream(uri))) {
                    java.util.zip.ZipEntry e;
                    while ((e = zin.getNextEntry()) != null) {
                        String base = new File(e.getName()).getName();
                        if (e.isDirectory()) continue;
                        if (base.equals("meta.json")) {
                            java.io.ByteArrayOutputStream bo = new java.io.ByteArrayOutputStream();
                            byte[] buf = new byte[8192];
                            int n;
                            while ((n = zin.read(buf)) > 0) bo.write(buf, 0, n);
                            java.util.regex.Matcher m = java.util.regex.Pattern.compile("\"libraryName\"\\s*:\\s*\"([^\"]+)\"")
                                    .matcher(bo.toString("UTF-8"));
                            if (m.find()) wanted = m.group(1);
                        } else if (base.endsWith(".so")) {
                            copyDriverStream(zin, new File(dir, base));
                            if (soEntry == null) soEntry = base;
                        }
                    }
                }
                libName = wanted != null && new File(dir, wanted).exists() ? wanted : soEntry;
            } else {
                libName = picked.endsWith(".so") ? picked : picked + ".so";
                try (InputStream in = getContentResolver().openInputStream(uri)) {
                    if (in == null) throw new java.io.IOException("Cannot open selected file");
                    copyDriverStream(in, new File(dir, libName));
                }
            }
            if (libName == null) throw new java.io.IOException(t("No hay ningun .so dentro", "No .so file inside"));
            try (FileWriter w = new FileWriter(new File(dir, "active.txt"))) {
                w.write(libName + "\n");
            }
            showDriver();
            new AlertDialog.Builder(this)
                    .setTitle(t("Driver importado", "Driver imported"))
                    .setMessage(String.format(Locale.ROOT, t("%s\n\nCierra el juego por completo y abrelo otra vez. Para volver al driver del sistema pulsa Quitar.",
                            "%s\n\nClose the game completely and start it again. To go back to the system driver press Remove."), libName))
                    .setPositiveButton("OK", null)
                    .show();
        } catch (Exception e) {
            new AlertDialog.Builder(this)
                    .setTitle(t("No se pudo importar el driver", "Driver import failed"))
                    .setMessage(String.valueOf(e.getMessage()))
                    .setPositiveButton("OK", null)
                    .show();
        }
    }

    void exportLogs() {
        try {
            File dl = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS);
            if (!dl.exists()) dl.mkdirs();
            File out = new File(dl, "p4au-log.txt");
            StringBuilder sb = new StringBuilder();
            sb.append("=== Persona 4 Arena Ultimax Recomp Log Export ===\n");
            sb.append("Device: ").append(Build.MANUFACTURER).append(" ").append(Build.MODEL).append("\n");
            sb.append("Android: ").append(Build.VERSION.RELEASE).append(" (API ").append(Build.VERSION.SDK_INT).append(")\n");
            sb.append("Date: ").append(new java.util.Date().toString()).append("\n\n");

            try {
                Process p = Runtime.getRuntime().exec(new String[] {"logcat", "-d", "-t", "500"});
                try (BufferedReader br = new BufferedReader(new java.io.InputStreamReader(p.getInputStream()))) {
                    String line;
                    while ((line = br.readLine()) != null) sb.append(line).append("\n");
                }
            } catch (Exception e) {
                sb.append("logcat capture error: ").append(e.getMessage()).append("\n");
            }

            File nxLog = new File(dataDir(), "nx.log");
            if (nxLog.exists()) {
                sb.append("\n=== nx.log ===\n");
                try (BufferedReader br = new BufferedReader(new FileReader(nxLog))) {
                    String line;
                    while ((line = br.readLine()) != null) sb.append(line).append("\n");
                }
            }

            File nxLogPrev = new File(dataDir(), "nx.log.prev");
            if (nxLogPrev.exists()) {
                sb.append("\n=== nx.log.prev ===\n");
                try (BufferedReader br = new BufferedReader(new FileReader(nxLogPrev))) {
                    String line;
                    while ((line = br.readLine()) != null) sb.append(line).append("\n");
                }
            }

            try (FileWriter fw = new FileWriter(out)) {
                fw.write(sb.toString());
            }

            Toast.makeText(this, t("Registros exportados a Download/p4au-log.txt",
                    "Logs exported to Download/p4au-log.txt"), Toast.LENGTH_SHORT).show();

            Uri logUri = Uri.parse("content://" + getPackageName() + ".logprovider" + out.getAbsolutePath());
            Intent share = new Intent(Intent.ACTION_SEND);
            share.setType("text/plain");
            share.putExtra(Intent.EXTRA_STREAM, logUri);
            share.putExtra(Intent.EXTRA_SUBJECT, "Persona 4 Arena Ultimax Debug Log");
            share.setClipData(android.content.ClipData.newRawUri("Log", logUri));
            share.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
            startActivity(Intent.createChooser(share, t("Compartir archivo de registros", "Share log file")));
        } catch (Exception e) {
            Toast.makeText(this, t("Error al exportar registros: " + e.getMessage(),
                    "Error exporting logs: " + e.getMessage()), Toast.LENGTH_LONG).show();
        }
    }

    // ---- UI helpers -------------------------------------------------------------------------------------------
    int dp(int v) { return Math.round(v * getResources().getDisplayMetrics().density); }

    static GradientDrawable rounded(int color, float radiusPx) {
        GradientDrawable d = new GradientDrawable();
        d.setColor(color);
        d.setCornerRadius(radiusPx);
        return d;
    }

    GradientDrawable cardBg() {
        GradientDrawable d = new GradientDrawable();
        d.setColor(CARD);
        d.setCornerRadius(dp(3));
        d.setStroke(dp(1), CARD_STROKE);
        return d;
    }

    TextView labelView(String text, int sizeSp, int color) {
        TextView v = new TextView(this);
        v.setText(text);
        v.setTextSize(sizeSp);
        v.setTextColor(color);
        return v;
    }

    Button button(String text, boolean primary) {
        ChannelButton b = new ChannelButton(this, primary);
        b.setText(text);
        b.setAllCaps(false);
        b.setTextSize(13.5f);
        b.setTypeface(Typeface.create(Typeface.DEFAULT_BOLD, Typeface.ITALIC));
        b.setTextColor(primary ? Color.rgb(10, 11, 18) : Color.rgb(238, 238, 248));
        b.setGravity(Gravity.CENTER);
        b.setMinWidth(0);
        b.setMinimumWidth(0);
        b.setMinHeight(dp(38));
        b.setMinimumHeight(0);
        b.setPadding(dp(18), dp(7), dp(18), dp(7));
        b.setBackground(null);
        try { b.setStateListAnimator(null); } catch (Throwable ignored) {}
        return b;
    }

    void styleChip(Button b, boolean selected) {
        if (b instanceof ChannelButton) {
            ((ChannelButton) b).setAccent(selected);
            b.setTextColor(selected ? Color.rgb(10, 11, 18) : Color.rgb(238, 238, 248));
            b.invalidate();
            return;
        }
        b.setBackground(rounded(selected ? ACCENT : CHIP, dp(3)));
        b.setTextColor(selected ? Color.BLACK : TEXT);
    }

    View sectionTitle(String text) {
        SlantTag v = new SlantTag(text);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, dp(22));
        lp.setMargins(dp(4), dp(14), dp(4), dp(6));
        v.setLayoutParams(lp);
        return v;
    }

    LinearLayout card() {
        ChannelCard c = new ChannelCard();
        c.setPadding(dp(18), dp(12), dp(18), dp(12));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.bottomMargin = dp(12);
        c.setLayoutParams(lp);
        return c;
    }

    LinearLayout page() {
        LinearLayout p = new LinearLayout(this);
        p.setOrientation(LinearLayout.VERTICAL);
        p.setVisibility(View.GONE);
        return p;
    }

    LinearLayout textColumn(String title, String desc) {
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        TextView tv = labelView(title, 14, TEXT);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        col.addView(tv);
        if (desc != null && !desc.isEmpty()) {
            TextView d = labelView(desc, 12, MUTED);
            d.setLineSpacing(dp(1), 1.0f);
            d.setPadding(0, dp(2), dp(10), 0);
            col.addView(d);
        }
        return col;
    }

    void addRow(LinearLayout parent, String title, String desc, View right) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(0, dp(8), 0, dp(8));
        LinearLayout col = textColumn(title, desc);
        row.addView(col, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        if (right != null) {
            LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            rlp.setMargins(dp(10), 0, 0, 0);
            row.addView(right, rlp);
        }
        parent.addView(row);
    }

    void addSummaryRow(LinearLayout parent, String title, TextView summary, String buttonText, View.OnClickListener click) {
        if (parent.getChildCount() > 0) {
            View dv = new View(this);
            dv.setBackgroundColor(Color.rgb(38, 42, 66));
            LinearLayout.LayoutParams dlp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, dp(1));
            dlp.setMargins(0, dp(4), 0, dp(4));
            parent.addView(dv, dlp);
        }
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        TextView titleView = labelView(title, 11, MUTED);
        titleView.setTypeface(Typeface.DEFAULT_BOLD);
        titleView.setLetterSpacing(0.03f);
        col.addView(titleView);
        summary.setTextSize(15);
        summary.setTypeface(Typeface.DEFAULT_BOLD);
        summary.setTextColor(TEXT);
        summary.setPadding(0, dp(2), dp(10), 0);
        col.addView(summary);
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setPadding(0, dp(8), 0, dp(8));
        row.addView(col, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        Button b = button(buttonText, false);
        b.setOnClickListener(click);
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        blp.setMargins(dp(10), 0, 0, 0);
        row.addView(b, blp);
        parent.addView(row);
    }

    static final class ChoiceRow {
        final String key;
        final String[] values;
        final List<Button> buttons = new ArrayList<>();
        ChoiceRow(String key, String[] values) { this.key = key; this.values = values; }
    }

    static final class SwitchRow {
        final String key, onValue, offValue, defaultValue;
        final Switch view;
        SwitchRow(String key, String onValue, String offValue, String defaultValue, Switch view) {
            this.key = key; this.onValue = onValue; this.offValue = offValue; this.defaultValue = defaultValue;
            this.view = view;
        }
        boolean isOn(Map<String, String> cfg) {
            String v = cfg.containsKey(key) ? cfg.get(key) : defaultValue;
            return onValue.equals(v);
        }
    }

    void addSwitch(LinearLayout parent, String title, String desc, final String key, String onValue, String offValue,
                   String defaultValue, boolean rightAligned) {
        final Switch sw = new Switch(this);
        sw.setText("");
        sw.setShowText(false);
        sw.setThumbTintList(ColorStateList.valueOf(ACCENT));
        sw.setTrackTintList(ColorStateList.valueOf(CARD_STROKE));
        sw.setChecked((config.containsKey(key) ? config.get(key) : defaultValue).equals(onValue));
        sw.setTextColor(TEXT);
        sw.setOnCheckedChangeListener(new CompoundButton.OnCheckedChangeListener() {
            @Override
            public void onCheckedChanged(CompoundButton b, boolean checked) {
                if (updatingUi) return;
                config.put(key, checked ? onValue : offValue);
                save();
                syncUi();
            }
        });
        switchRows.add(new SwitchRow(key, onValue, offValue, defaultValue, sw));
        if (rightAligned) {
            addRow(parent, title, desc, sw);
        } else {
            LinearLayout col = textColumn(title, desc);
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setPadding(0, dp(12), 0, dp(12));
            row.addView(col, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
            row.addView(sw);
            parent.addView(row);
        }
    }

    void addChoice(LinearLayout parent, final String key, String title, String desc, final String[] values, String[] labels) {
        LinearLayout block = new LinearLayout(this);
        block.setOrientation(LinearLayout.VERTICAL);
        block.setPadding(0, dp(12), 0, dp(12));
        block.addView(textColumn(title, desc));
        HorizontalScrollView hs = new HorizontalScrollView(this);
        hs.setHorizontalScrollBarEnabled(false);
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setPadding(0, dp(10), 0, 0);
        final ChoiceRow choice = new ChoiceRow(key, values);
        for (int i = 0; i < values.length; i++) {
            final int idx = i;
            final Button b = button(labels[i], false);
            styleChip(b, false);
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            lp.setMargins(0, 0, dp(8), 0);
            b.setLayoutParams(lp);
            b.setOnClickListener(new View.OnClickListener() {
                @Override
                public void onClick(View v) {
                    if (updatingUi) return;
                    if ("__resolution".equals(key)) setResolution(values[idx]);
                    else if ("__scene_scale".equals(key)) setSceneScale(values[idx]);
                    else config.put(key, values[idx]);
                    save();
                    syncUi();
                }
            });
            choice.buttons.add(b);
            row.addView(b);
        }
        hs.addView(row);
        block.addView(hs, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        choiceBlocks.add(choice);
        parent.addView(block);
    }

    final List<ChoiceRow> choiceBlocks = new ArrayList<>();

    // ---- configuration helpers --------------------------------------------------------------------------------
    String screenResolution() {
        String r = config.get("resolution");
        if (r == null || r.isEmpty()) r = config.get("NX_RES");
        if (r != null) {
            for (String v : RES_VALUES) if (v.equals(r)) return v;
            unsignedParse:
            {
                int h = 0;
                if (r.endsWith("p")) {
                    try { h = Integer.parseInt(r.substring(0, r.length() - 1)); } catch (Exception ignored) { h = 0; }
                } else if (r.contains("x")) {
                    try { h = Integer.parseInt(r.substring(r.indexOf('x') + 1)); } catch (Exception ignored) { h = 0; }
                }
                if (h > 0) {
                    if (h <= 500) return "480p";
                    if (h <= 570) return "540p";
                    if (h <= 660) return "600p";
                    if (h <= 800) return "720p";
                    return "1080p";
                }
            }
        }
        return "0".equals(config.get("NX_HANDHELD")) ? "1080p" : "720p";
    }

    static String renderResolution(String res) {
        switch (res) {
            case "480p": return "854x480";
            case "540p": return "960x540";
            case "600p": return "1066x600";
            case "1080p": return "1920x1080";
            default: return "1280x720";
        }
    }

    void setResolution(String res) {
        config.put("resolution", res);
        config.put("NX_RES", res);
        config.put("NX_RENDER_RES", renderResolution(res));
        config.put("NX_HANDHELD", "1080p".equals(res) ? "0" : "1");
    }

    String sceneScalePref() {
        String v = config.get("scene_scale_pref");
        if ("1".equals(v)) return "1.0";
        if (isSceneValue(v)) return v;
        v = config.get("NX_SCENE_SCALE");
        if ("1".equals(v)) return "1.0";
        if (isSceneValue(v) && !"1.0".equals(v)) return v;
        return "0.5";
    }

    static boolean isSceneValue(String v) {
        if (v == null) return false;
        for (String s : SCENE_VALUES) if (s.equals(v)) return true;
        return "1".equals(v);
    }

    boolean perfModeOn() {
        String pm = config.get("NX_PERF_MODE");
        if (pm != null) return "1".equals(pm);
        String sc = config.get("NX_SCENE_SCALE");
        if (sc != null) {
            try { return Float.parseFloat(sc) < 0.999f; } catch (Exception ignored) {}
        }
        return true;
    }

    void setPerfMode(boolean on) {
        config.put("NX_PERF_MODE", on ? "1" : "0");
        config.put("NX_SCENE_SCALE", on ? sceneScalePref() : "1.0");
    }

    void setSceneScale(String v) {
        config.put("scene_scale_pref", v);
        config.put("NX_SCENE_SCALE", perfModeOn() ? v : "1.0");
    }

    String choiceCurrent(String key) {
        if ("__resolution".equals(key)) return screenResolution();
        if ("__scene_scale".equals(key)) return sceneScalePref();
        if ("NX_TOUCH_STYLE".equals(key)) {
            String v = config.get(key);
            return v == null || v.isEmpty() ? "crt" : v;
        }
        return config.get(key);
    }

    void setDefault(Map<String, String> cfg, String key, String value) {
        if (!cfg.containsKey(key) || cfg.get(key).isEmpty()) cfg.put(key, value);
    }

    void hideSystemBars() {
        getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                | View.SYSTEM_UI_FLAG_LAYOUT_STABLE | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_FULLSCREEN);
    }

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN
                | WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        getWindow().setBackgroundDrawable(midnightBg());
        load();
        ensureOnlineDefaults();
        buildUi();
        refresh();
        hideSystemBars();
        autoLoginRememberedAsync();
        checkForUpdates();
    }

    static int[] parseVersion(String value) {
        String text = value == null ? "" : value.trim();
        if (text.startsWith("v") || text.startsWith("V")) text = text.substring(1);
        int dash = text.indexOf('-');
        if (dash >= 0) text = text.substring(0, dash);
        String[] parts = text.split("\\.");
        int[] outv = new int[4];
        for (int i = 0; i < Math.min(parts.length, 4); i++) {
            try { outv[i] = Integer.parseInt(parts[i]); } catch (Exception ignored) { outv[i] = 0; }
        }
        return outv;
    }

    static boolean isNewerVersion(String latest, String current) {
        int[] a = parseVersion(latest), b = parseVersion(current);
        for (int i = 0; i < 4; i++) if (a[i] != b[i]) return a[i] > b[i];
        return false;
    }

    void toastUpdate(String message) {
        runOnUiThread(() -> {
            if (!isFinishing()) Toast.makeText(Launcher.this, message, Toast.LENGTH_LONG).show();
        });
    }

    void checkForUpdates() {
        checkForUpdates(false);
    }

    void checkForUpdates(boolean manual) {
        if (!manual && (updateChecked || "1".equals(System.getenv("P4AU_NO_UPDATE_CHECK")))) return;
        updateChecked = true;
        if (updateDownloading) return;
        if (manual) toastUpdate(t("Buscando actualización en GitHub...", "Checking GitHub for updates..."));
        new Thread(() -> {
            try {
                HttpURLConnection c = (HttpURLConnection) new URL(GITHUB_LATEST_API).openConnection();
                c.setConnectTimeout(6000);
                c.setReadTimeout(6000);
                c.setRequestProperty("User-Agent", "P4AU-Launcher/" + APP_VERSION);
                c.setRequestProperty("Accept", "application/vnd.github+json");
                if (c.getResponseCode() != 200) {
                    if (manual) toastUpdate(t("No se pudo consultar GitHub.", "Could not check GitHub."));
                    return;
                }
                StringBuilder sb = new StringBuilder();
                try (BufferedReader r = new BufferedReader(new InputStreamReader(c.getInputStream(), StandardCharsets.UTF_8))) {
                    String line;
                    while ((line = r.readLine()) != null) sb.append(line);
                }
                JSONObject rel = new JSONObject(sb.toString());
                final String tag = rel.optString("tag_name", "");
                if (!isNewerVersion(tag, APP_VERSION)) {
                    if (manual) toastUpdate(t("Ya tienes la última versión (" + APP_VERSION + ").",
                            "You already have the latest version (" + APP_VERSION + ")."));
                    return;
                }
                String url = "", name = "";
                org.json.JSONArray assets = rel.optJSONArray("assets");
                if (assets != null) {
                    for (int i = 0; i < assets.length(); i++) {
                        JSONObject a = assets.optJSONObject(i);
                        if (a == null) continue;
                        String n = a.optString("name", ""), u = a.optString("browser_download_url", "");
                        if (n.startsWith("P4AU-Android-") && n.endsWith(".apk") && !u.isEmpty()) {
                            name = n; url = u; break;
                        }
                    }
                }
                if (url.isEmpty()) {
                    if (manual) toastUpdate(t("La release no incluye APK para Android.",
                            "The release does not include an Android APK."));
                    return;
                }
                final String fUrl = url, fName = name, fTag = tag;
                runOnUiThread(() -> {
                    if (isFinishing()) return;
                    new AlertDialog.Builder(Launcher.this)
                            .setTitle(t("Actualización disponible", "Update available"))
                            .setMessage(t("Hay una nueva versión de P4AU (" + fTag + ").\nActualmente tienes "
                                            + APP_VERSION + ".\n\n¿Descargar e instalar la actualización ahora?",
                                    "P4AU " + fTag + " is available.\nYou have " + APP_VERSION
                                            + ".\n\nDownload and install now?"))
                            .setPositiveButton(t("Actualizar", "Update"),
                                    (d, w) -> downloadUpdate(fUrl, fName, fTag))
                            .setNegativeButton(t("Ahora no", "Later"), null)
                            .show();
                });
            } catch (Exception e) {
                if (manual) toastUpdate(t("No se pudo consultar GitHub.", "Could not check GitHub."));
            }
        }, "p4au-update-check").start();
    }

    void downloadUpdate(String url, String name, String tag) {
        if (updateDownloading) return;
        updateDownloading = true;
        Toast.makeText(this, t("Descargando actualización " + tag + "...", "Downloading update " + tag + "..."),
                Toast.LENGTH_LONG).show();
        new Thread(() -> {
            try {
                HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
                c.setConnectTimeout(12000);
                c.setReadTimeout(120000);
                c.setRequestProperty("User-Agent", "P4AU-Launcher/" + APP_VERSION);
                if (c.getResponseCode() != 200) throw new IllegalStateException("HTTP " + c.getResponseCode());
                File apk = new File(getCacheDir(), UpdateProvider.APK);
                try (InputStream in = c.getInputStream(); OutputStream out = new FileOutputStream(apk)) {
                    byte[] buf = new byte[64 * 1024];
                    int n;
                    while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
                }
                runOnUiThread(() -> { updateDownloading = false; installUpdate(tag); });
            } catch (Exception e) {
                runOnUiThread(() -> {
                    updateDownloading = false;
                    Toast.makeText(Launcher.this, t("No se pudo descargar la actualización: ", "Update download failed: ")
                            + e.getMessage(), Toast.LENGTH_LONG).show();
                });
            }
        }, "p4au-update-download").start();
    }

    void installUpdate(String tag) {
        if (Build.VERSION.SDK_INT >= 26 && !getPackageManager().canRequestPackageInstalls()) {
            Toast.makeText(this, t("Permite instalar aplicaciones desconocidas para P4AU y vuelve a intentar la actualización.",
                    "Allow installing unknown apps for P4AU, then try the update again."), Toast.LENGTH_LONG).show();
            try {
                startActivity(new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                        Uri.parse("package:" + getPackageName())));
            } catch (Exception ignored) {
            }
            return;
        }
        Uri uri = UpdateProvider.apkUri();
        Intent i = new Intent(Intent.ACTION_VIEW);
        i.setDataAndType(uri, "application/vnd.android.package-archive");
        i.setClipData(android.content.ClipData.newRawUri("apk", uri));
        i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_ACTIVITY_NEW_TASK);
        try {
            startActivity(i);
            Toast.makeText(this, t("Instalando actualización " + tag + "...", "Installing update " + tag + "..."),
                    Toast.LENGTH_LONG).show();
        } catch (Exception e) {
            Toast.makeText(this, t("No se pudo abrir el instalador: ", "Could not open installer: ") + e.getMessage(),
                    Toast.LENGTH_LONG).show();
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) hideSystemBars();
    }

    String cloudServer() { return prefs().getString("nex_server", DEFAULT_NEX_SERVER).trim(); }
    String cloudToken() { return prefs().getString("nex_account_token", "").trim(); }
    String cloudPid() { return prefs().getString("nex_account_pid", "").trim(); }

    String cloudFolder() {
        try {
            List<LocalUser> users = readLocalUsers();
            if (users.isEmpty()) return "save";
            return users.get(selectedLocalUserIndex(users)).saveFolder();
        } catch (Exception e) {
            return "save";
        }
    }

    void setCloudBusy(boolean busy) {
        cloudBusy = busy;
        if (cloudUploadBtn != null) cloudUploadBtn.setEnabled(!busy);
        if (cloudRestoreBtn != null) cloudRestoreBtn.setEnabled(!busy);
        if (busy && cloudSummary != null) cloudSummary.setText(t("Conectando con la nube…", "Talking to the cloud…"));
    }

    void refreshCloudSummary() {
        if (cloudSummary == null) return;
        final String token = cloudToken();
        if (token.isEmpty()) {
            lastCloudToken = "";
            cloudSummary.setText(t("Inicia sesión en la cuenta del servidor para usar la nube.",
                    "Sign in to the server account to use cloud saves."));
            return;
        }
        lastCloudToken = token;
        if (cloudMetaLoading) return;
        cloudMetaLoading = true;
        final String server = cloudServer();
        new Thread(new Runnable() {
            @Override public void run() {
                final String text = CloudSave.metaSummary(server, token);
                cloudMetaLoading = false;
                runOnUiThread(new Runnable() {
                    @Override public void run() {
                        if (cloudSummary != null) cloudSummary.setText(text);
                    }
                });
            }
        }, "p4au-cloud-meta").start();
    }

    void cloudUpload() {
        if (cloudBusy) return;
        if (cloudToken().isEmpty() || cloudPid().isEmpty()) {
            tell(t("Partida en la nube", "Cloud save"),
                    t("Inicia sesión en la cuenta del servidor para subir tu partida.",
                            "Sign in to the server account to upload your save."));
            return;
        }
        new AlertDialog.Builder(this)
                .setTitle(t("Subir partida a la nube", "Upload save to cloud"))
                .setMessage(t("Se subirá el guardado local del usuario seleccionado y se reemplazará el de la nube.",
                        "The selected user's local save will be uploaded and replace the cloud copy."))
                .setPositiveButton(t("Subir", "Upload"), new DialogInterface.OnClickListener() {
                    @Override public void onClick(DialogInterface d, int w) {
                        setCloudBusy(true);
                        final File dir = dataDir();
                        final String server = cloudServer(), token = cloudToken(), pid = cloudPid();
                        final String folder = cloudFolder();
                        new Thread(new Runnable() {
                            @Override public void run() {
                                final String err = CloudSave.uploadNow(dir, server, token, pid, folder, prefs());
                                runOnUiThread(new Runnable() {
                                    @Override public void run() {
                                        setCloudBusy(false);
                                        Toast.makeText(Launcher.this, err.isEmpty()
                                                ? t("Partida subida a la nube", "Save uploaded to cloud") : err,
                                                Toast.LENGTH_LONG).show();
                                        refreshCloudSummary();
                                    }
                                });
                            }
                        }, "p4au-cloud-upload").start();
                    }
                })
                .setNegativeButton(t("Cancelar", "Cancel"), null)
                .show();
    }

    void cloudRestore() {
        if (cloudBusy) return;
        if (cloudToken().isEmpty() || cloudPid().isEmpty()) {
            tell(t("Partida en la nube", "Cloud save"),
                    t("Inicia sesión en la cuenta del servidor para restaurar tu partida.",
                            "Sign in to the server account to restore your save."));
            return;
        }
        new AlertDialog.Builder(this)
                .setTitle(t("Restaurar partida desde la nube", "Restore save from cloud"))
                .setMessage(t("Se reemplazará el guardado local del usuario seleccionado por el de la nube.",
                        "The selected user's local save will be replaced by the cloud copy."))
                .setPositiveButton(t("Restaurar", "Restore"), new DialogInterface.OnClickListener() {
                    @Override public void onClick(DialogInterface d, int w) {
                        setCloudBusy(true);
                        final File dir = dataDir();
                        final String server = cloudServer(), token = cloudToken(), pid = cloudPid();
                        final String folder = cloudFolder();
                        new Thread(new Runnable() {
                            @Override public void run() {
                                final String err = CloudSave.restoreNow(dir, server, token, pid, folder, prefs());
                                runOnUiThread(new Runnable() {
                                    @Override public void run() {
                                        setCloudBusy(false);
                                        Toast.makeText(Launcher.this, err.isEmpty()
                                                ? t("Partida restaurada desde la nube", "Save restored from cloud") : err,
                                                Toast.LENGTH_LONG).show();
                                        refreshCloudSummary();
                                    }
                                });
                            }
                        }, "p4au-cloud-restore").start();
                    }
                })
                .setNegativeButton(t("Cancelar", "Cancel"), null)
                .show();
    }

    JSONObject friendsHttp(String method, JSONObject body) {
        String token = cloudToken();
        String server = cloudServer();
        if (token.isEmpty() || server.isEmpty()) return null;
        String base = server.startsWith("http://") || server.startsWith("https://") ? server : "http://" + server;
        if (base.endsWith("/")) base = base.substring(0, base.length() - 1);
        HttpURLConnection conn = null;
        try {
            URL url = new URL(base + "/api/friends");
            conn = (HttpURLConnection) url.openConnection();
            conn.setRequestMethod(method);
            conn.setConnectTimeout(8000);
            conn.setReadTimeout(12000);
            conn.setRequestProperty("Authorization", "Bearer " + token);
            conn.setRequestProperty("Content-Type", "application/json");
            if (body != null) {
                byte[] out = body.toString().getBytes(StandardCharsets.UTF_8);
                conn.setDoOutput(true);
                conn.setFixedLengthStreamingMode(out.length);
                try (OutputStream os = conn.getOutputStream()) { os.write(out); }
            }
            int code = conn.getResponseCode();
            InputStream in = code >= 400 ? conn.getErrorStream() : conn.getInputStream();
            if (in == null) return null;
            java.io.ByteArrayOutputStream bos = new java.io.ByteArrayOutputStream();
            byte[] buf = new byte[4096];
            int n;
            while ((n = in.read(buf)) >= 0) bos.write(buf, 0, n);
            return new JSONObject(new String(bos.toByteArray(), StandardCharsets.UTF_8));
        } catch (Exception e) {
            return null;
        } finally {
            if (conn != null) conn.disconnect();
        }
    }

    void refreshFriendsSummary() {
        if (friendsSummary == null) return;
        final String token = cloudToken();
        if (token.isEmpty()) {
            lastFriendsToken = "";
            friendsSummary.setText(t("Inicia sesión en la cuenta del servidor para usar amigos.",
                    "Sign in to the server account to use friends."));
            return;
        }
        lastFriendsToken = token;
        if (friendsMetaLoading) return;
        friendsMetaLoading = true;
        new Thread(new Runnable() {
            @Override public void run() {
                final JSONObject obj = friendsHttp("GET", null);
                friendsMetaLoading = false;
                runOnUiThread(new Runnable() {
                    @Override public void run() {
                        if (friendsSummary == null || obj == null) return;
                        int nf = obj.optJSONArray("friends") == null ? 0 : obj.optJSONArray("friends").length();
                        int nr = obj.optJSONArray("incoming") == null ? 0 : obj.optJSONArray("incoming").length();
                        friendsSummary.setText(t(nf + " amigo(s) · " + nr + " solicitud(es) pendiente(s)",
                                nf + " friend(s) · " + nr + " pending request(s)"));
                    }
                });
            }
        }, "p4au-friends-meta").start();
    }

    void runFriendAction(String action, JSONObject payload) {
        if (cloudToken().isEmpty() || cloudPid().isEmpty()) {
            tell(t("Amigos", "Friends"), t("Inicia sesión en la cuenta del servidor.",
                    "Sign in to the server account."));
            return;
        }
        new Thread(new Runnable() {
            @Override public void run() {
                JSONObject req = payload == null ? new JSONObject() : payload;
                try { req.put("action", action); } catch (Exception ignored) {}
                final JSONObject res = friendsHttp("POST", req);
                runOnUiThread(new Runnable() {
                    @Override public void run() {
                        String msg = res != null && res.optBoolean("ok", false)
                                ? res.optString("message", t("Listo", "Done"))
                                : (res == null ? t("No se pudo conectar", "Could not connect")
                                        : res.optString("error", t("Error", "Error")));
                        Toast.makeText(Launcher.this, msg, Toast.LENGTH_SHORT).show();
                        refreshFriendsSummary();
                        if (friendsDialog != null && friendsDialog.isShowing()) {
                            friendsDialog.dismiss();
                            openFriends();
                        }
                    }
                });
            }
        }, "p4au-friends").start();
    }

    void openFriends() {
        if (cloudToken().isEmpty() || cloudPid().isEmpty()) {
            tell(t("Amigos", "Friends"), t("Inicia sesión en la cuenta del servidor para usar amigos.",
                    "Sign in to the server account to use friends."));
            return;
        }
        new Thread(new Runnable() {
            @Override public void run() {
                final JSONObject obj = friendsHttp("GET", null);
                runOnUiThread(new Runnable() {
                    @Override public void run() { showFriendsDialog(obj); }
                });
            }
        }, "p4au-friends-open").start();
    }

    void showFriendsDialog(JSONObject obj) {
        if (obj == null || !obj.optBoolean("ok", false)) {
            tell(t("Amigos", "Friends"), t("No se pudo cargar la lista de amigos.",
                    "Could not load the friend list."));
            return;
        }
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(20), dp(8), dp(20), dp(8));
        final EditText target = formInput(t("usuario o PID", "username or PID"), "");
        LinearLayout addRow = new LinearLayout(this);
        addRow.setOrientation(LinearLayout.HORIZONTAL);
        addRow.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams elp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1);
        elp.setMargins(0, 0, dp(8), 0);
        addRow.addView(target, elp);
        Button addBtn = button(t("Añadir", "Add"), true);
        addBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                String val = target.getText().toString().trim();
                if (val.isEmpty()) return;
                JSONObject p = new JSONObject();
                try {
                    if (val.matches("\\d+")) p.put("pid", val);
                    else p.put("username", val);
                } catch (Exception ignored) {}
                runFriendAction("add", p);
            }
        });
        addRow.addView(addBtn);
        box.addView(labelView(t("Añadir amigo por usuario o PID", "Add friend by username or PID"), 13, MUTED));
        box.addView(addRow);

        java.util.function.BiConsumer<String, org.json.JSONArray> section =
                (title, arr) -> {
                    box.addView(labelView(title, 13, ACCENT));
                    if (arr == null || arr.length() == 0) {
                        box.addView(labelView("—", 14, MUTED));
                        return;
                    }
                    for (int i = 0; i < arr.length(); i++) {
                        final JSONObject o = arr.optJSONObject(i);
                        if (o == null) continue;
                        final String pid = o.optString("pid", "");
                        String name = o.optString("name", pid);
                        if (o.optBoolean("online", false)) name += " · online";
                        LinearLayout row = new LinearLayout(this);
                        row.setOrientation(LinearLayout.HORIZONTAL);
                        row.setGravity(Gravity.CENTER_VERTICAL);
                        row.setPadding(0, dp(5), 0, dp(5));
                        TextView tv = labelView(name, 15, TEXT);
                        row.addView(tv, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
                        if ("Solicitudes recibidas".equals(title) || "Incoming requests".equals(title)) {
                            Button ok = button("✓", true);
                            ok.setOnClickListener(new View.OnClickListener() {
                                @Override public void onClick(View v) {
                                    JSONObject p = new JSONObject();
                                    try { p.put("pid", pid); } catch (Exception ignored) {}
                                    runFriendAction("accept", p);
                                }
                            });
                            Button no = button("✕", false);
                            no.setOnClickListener(new View.OnClickListener() {
                                @Override public void onClick(View v) {
                                    JSONObject p = new JSONObject();
                                    try { p.put("pid", pid); } catch (Exception ignored) {}
                                    runFriendAction("deny", p);
                                }
                            });
                            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(dp(46), ViewGroup.LayoutParams.WRAP_CONTENT);
                            lp.setMargins(dp(4), 0, 0, 0);
                            row.addView(ok, lp);
                            row.addView(no, lp);
                        } else if ("Solicitudes enviadas".equals(title) || "Sent requests".equals(title)) {
                            Button cancel = button(t("Cancelar", "Cancel"), false);
                            cancel.setOnClickListener(new View.OnClickListener() {
                                @Override public void onClick(View v) {
                                    JSONObject p = new JSONObject();
                                    try { p.put("pid", pid); } catch (Exception ignored) {}
                                    runFriendAction("cancel", p);
                                }
                            });
                            row.addView(cancel);
                        } else {
                            Button del = button(t("Quitar", "Remove"), false);
                            del.setOnClickListener(new View.OnClickListener() {
                                @Override public void onClick(View v) {
                                    JSONObject p = new JSONObject();
                                    try { p.put("pid", pid); } catch (Exception ignored) {}
                                    runFriendAction("remove", p);
                                }
                            });
                            row.addView(del);
                        }
                        box.addView(row);
                    }
                };
        section.accept(t("Solicitudes recibidas", "Incoming requests"), obj.optJSONArray("incoming"));
        section.accept(t("Solicitudes enviadas", "Sent requests"), obj.optJSONArray("outgoing"));
        section.accept(t("Amigos", "Friends"), obj.optJSONArray("friends"));

        AlertDialog dialog = new AlertDialog.Builder(this)
                .setTitle(t("Amigos", "Friends"))
                .setView(formScroll(box))
                .setPositiveButton(t("Cerrar", "Close"), null)
                .create();
        friendsDialog = dialog;
        showFormDialog(dialog);
    }

    void buildUi() {
        FrameLayout shell = new FrameLayout(this);
        shell.addView(new MidnightBackdropView(), new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(Color.TRANSPARENT);
        shell.addView(root, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        // Fixed header: title/status on the left, Play on the right.
        LinearLayout header = new LinearLayout(this);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setGravity(Gravity.CENTER_VERTICAL);
        header.setPadding(dp(24), dp(10), dp(24), dp(8));
        LinearLayout titles = new LinearLayout(this);
        titles.setOrientation(LinearLayout.VERTICAL);
        TextView title = labelView("P4AU", 25, TEXT);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setLetterSpacing(0.04f);
        titles.addView(title);
        status = labelView("", 12, MUTED);
        status.setPadding(0, dp(2), dp(14), 0);
        status.setMaxLines(1);
        status.setEllipsize(TextUtils.TruncateAt.MIDDLE);
        titles.addView(status);
        header.addView(titles, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        play = button(t("Jugar", "Play"), true);
        play.setTextSize(15);
        LinearLayout.LayoutParams playLp = new LinearLayout.LayoutParams(dp(160), dp(42));
        playLp.setMargins(dp(16), 0, 0, 0);
        header.addView(play, playLp);
        play.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                if (readyToPlay()) launch();
            }
        });
        root.addView(header);

        View divider = new View(this);
        divider.setBackgroundColor(GOLD);
        root.addView(divider, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(2)));

        float widthDp = getResources().getDisplayMetrics().widthPixels / getResources().getDisplayMetrics().density;
        int sidePad = dp((int) Math.max(14f, (widthDp - 760f) / 2f));

        final ScrollView[] scrollRef = new ScrollView[1];
        final LinearLayout[] pages = new LinearLayout[5];
        final ChannelTab[] tabs = new ChannelTab[5];
        LinearLayout tabBar = new LinearLayout(this);
        tabBar.setOrientation(LinearLayout.HORIZONTAL);
        tabBar.setPadding(sidePad, dp(8), sidePad, dp(8));
        tabBar.setBackgroundColor(Color.TRANSPARENT);
        String[] tabNames = {t("Jugar", "Play"), "Online", t("Ajustes", "Settings"),
                t("Táctil", "Touch"), t("Sistema", "System")};
        for (int i = 0; i < tabs.length; i++) {
            final int idx = i;
            ChannelTab tb = new ChannelTab(tabNames[i], i == 0);
            LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(0, dp(38), 1f);
            tlp.setMargins(dp(3), 0, dp(3), 0);
            tb.setLayoutParams(tlp);
            tb.setOnClickListener(new View.OnClickListener() {
                @Override public void onClick(View v) {
                    for (int j = 0; j < pages.length; j++) {
                        pages[j].setVisibility(j == idx ? View.VISIBLE : View.GONE);
                        tabs[j].setSelectedTab(j == idx);
                    }
                    if (scrollRef[0] != null) {
                        scrollRef[0].scrollTo(0, 0);
                    }
                }
            });
            tabs[i] = tb;
            tabBar.addView(tb);
        }
        root.addView(tabBar);
        View tabDivider = new View(this);
        tabDivider.setBackgroundColor(Color.rgb(31, 35, 62));
        root.addView(tabDivider, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(1)));

        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        scroll.setVerticalScrollBarEnabled(false);
        scroll.setBackgroundColor(Color.TRANSPARENT);
        scrollRef[0] = scroll;
        LinearLayout content = new LinearLayout(this);
        content.setOrientation(LinearLayout.VERTICAL);
        content.setPadding(sidePad, dp(10), sidePad, dp(22));
        for (int i = 0; i < pages.length; i++) {
            pages[i] = page();
            content.addView(pages[i]);
        }
        pages[0].setVisibility(View.VISIBLE);
        scroll.addView(content);
        LinearLayout playPage = pages[0];
        LinearLayout onlinePage = pages[1];
        LinearLayout settingsPage = pages[2];
        LinearLayout touchPage = pages[3];
        LinearLayout systemPage = pages[4];

        // ---- Juego ----
        playPage.addView(sectionTitle(t("Juego", "Game")));
        LinearLayout gameCard = card();
        gameSummary = new TextView(this);
        addSummaryRow(gameCard, t("Archivo del juego (.nsp / .xci)", "Game file (.nsp / .xci)"), gameSummary,
                t("Elegir", "Choose"), new View.OnClickListener() {
                    @Override public void onClick(View v) { pick(PICK_GAME, "*/*", false); }
                });
        updateSummary = new TextView(this);
        addSummaryRow(gameCard, t("Actualización 1.0.2 (.nsp / .xci)", "Update 1.0.2 (.nsp / .xci)"), updateSummary,
                t("Elegir", "Choose"), new View.OnClickListener() {
                    @Override public void onClick(View v) { pick(PICK_UPDATE, "*/*", false); }
                });
        keysSummary = new TextView(this);
        addSummaryRow(gameCard, t("Claves (prod.keys)", "Keys (prod.keys)"), keysSummary,
                t("Elegir", "Choose"), new View.OnClickListener() {
                    @Override public void onClick(View v) { pick(PICK_KEYS, "*/*", true); }
                });
        playPage.addView(gameCard);

        // ---- Rendimiento ----
        settingsPage.addView(sectionTitle(t("Rendimiento", "Performance")));
        LinearLayout perfCard = card();
        final Switch psw = new Switch(this);
        psw.setText("");
        psw.setShowText(false);
        psw.setThumbTintList(ColorStateList.valueOf(ACCENT));
        psw.setTrackTintList(ColorStateList.valueOf(CARD_STROKE));
        perfSwitch = psw;
        psw.setOnCheckedChangeListener(new CompoundButton.OnCheckedChangeListener() {
            @Override
            public void onCheckedChanged(CompoundButton b, boolean checked) {
                if (updatingUi) return;
                setPerfMode(checked);
                save();
                syncUi();
            }
        });
        addRow(perfCard, t("Modo rendimiento", "Performance mode"),
                t("60 fps con render 3D reducido.", "60 fps with reduced 3D render."), psw);
        perfNote = labelView("", 13, ACCENT);
        perfNote.setPadding(dp(4), 0, dp(4), dp(8));
        perfCard.addView(perfNote);

        addChoice(perfCard, "__resolution", t("Resolución de pantalla", "Screen resolution"),
                t("Tamaño de imagen e interfaz.", "Picture and UI size."), RES_VALUES, RES_LABELS);

        sceneScaleBlock = new LinearLayout(this);
        sceneScaleBlock.setOrientation(LinearLayout.VERTICAL);
        addChoice(sceneScaleBlock, "__scene_scale", t("Calidad 3D", "3D quality"),
                t("Escala gráfica del combate.", "Combat graphics scale."), SCENE_VALUES, SCENE_LABELS);
        perfCard.addView(sceneScaleBlock);

        addSwitch(perfCard, t("Saltar cuadros si va lento", "Skip frames when slow"),
                t("Solo si no llega a 60 fps.", "Only if it cannot reach 60 fps."),
                "NX_FRAMESKIP", "1", "0", "0", true);
        addChoice(perfCard, "GRAPHICS", t("Calidad de texturas", "Texture quality"),
                null,
                new String[] {"high", "medium", "low"},
                new String[] {t("Altas", "High"), t("Medias", "Medium"), t("Bajas", "Low")});
        settingsPage.addView(perfCard);

        // ---- Pantalla ----
        settingsPage.addView(sectionTitle(t("Pantalla", "Display")));
        LinearLayout displayCard = card();
        addSwitch(displayCard, t("Pantalla completa", "Fullscreen"),
                t("Estirar la imagen o dejar bordes.", "Stretch or keep black bars."),
                "NX_STRETCH", "1", "0", "0", true);
        addSwitch(displayCard, t("Contador de FPS", "FPS counter"),
                null, "NX_SHOW_FPS", "1", "0", "0", true);
        addChoice(displayCard, "NX_GAMEPAD_LAYOUT", t("Iconos del mando", "Gamepad icons"),
                t("Automático detecta el mando conectado.", "Automatic follows the connected controller."),
                new String[] {"auto", "0", "1", "2", "3"},
                new String[] {t("Automático", "Automatic"), t("Nintendo", "Nintendo"), t("Xbox / PC", "Xbox / PC"),
                        t("PlayStation", "PlayStation"), t("Teclado", "Keyboard")});
        settingsPage.addView(displayCard);

        // ---- Controles táctiles ----
        touchPage.addView(sectionTitle(t("Controles táctiles", "Touch controls")));
        LinearLayout touchCard = card();
        addSwitch(touchCard, t("Controles táctiles", "On-screen controls"),
                t("Botones en pantalla para jugar sin mando.", "Buttons on screen to play without a gamepad."),
                "NX_TOUCH_SHOW", "1", "0", "1", true);

        LinearLayout touchBox = new LinearLayout(this);
        touchBox.setOrientation(LinearLayout.VERTICAL);
        touchOptions = touchBox;
        addSwitch(touchBox, t("Ocultar botones (táctil invisible)", "Hide buttons (touch still works)"),
                t("Los toques siguen funcionando, pero los botones no se dibujan.",
                        "Touches still work, but buttons are not drawn."),
                "NX_TOUCH_HIDE", "1", "0", "0", true);
        addChoice(touchBox, "NX_TOUCH_STYLE", t("Estilo del HUD táctil", "Touch HUD style"),
                t("Aspecto de los botones en pantalla. CRT, Sumi-e y Glitch son los tres diseños nuevos.",
                        "Look of the on-screen buttons. CRT, Sumi-e and Glitch are the three new designs."),
                new String[] {"crt", "sumi", "glitch", "classic"},
                new String[] {"CRT Midnight", t("Tinta Sumi-e", "Sumi-e ink"), "Glitch TV", t("Clásico", "Classic")});
        addChoice(touchBox, "NX_TOUCH_SIZE", t("Tamaño de los botones", "Button size"), null,
                new String[] {"80", "100", "125"},
                new String[] {t("Pequeño", "Small"), t("Normal", "Normal"), t("Grande", "Large")});

        int opacity = 85;
        try {
            opacity = Integer.parseInt(config.get("NX_TOUCH_OPACITY"));
        } catch (Exception ignored) {
        }
        opacity = Math.max(10, Math.min(100, opacity));
        LinearLayout opacityBlock = new LinearLayout(this);
        opacityBlock.setOrientation(LinearLayout.VERTICAL);
        opacityBlock.setPadding(0, dp(6), 0, dp(6));
        opacityBlock.addView(textColumn(t("Opacidad de los controles", "Control opacity"),
                t("Brillo de todos los botones táctiles (10–100%).", "Brightness of all touch buttons (10–100%).")));
        LinearLayout opacityRow = new LinearLayout(this);
        opacityRow.setOrientation(LinearLayout.HORIZONTAL);
        opacityRow.setGravity(Gravity.CENTER_VERTICAL);
        opacityRow.setPadding(0, dp(4), 0, 0);
        touchOpacityBar = new SeekBar(this);
        touchOpacityBar.setMax(90);
        touchOpacityBar.setProgress(opacity - 10);
        touchOpacityValue = labelView(opacity + "%", 13, ACCENT);
        touchOpacityValue.setTypeface(Typeface.DEFAULT_BOLD);
        touchOpacityValue.setGravity(Gravity.CENTER);
        touchOpacityValue.setPadding(dp(8), 0, dp(2), 0);
        opacityRow.addView(touchOpacityBar, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        opacityRow.addView(touchOpacityValue, new LinearLayout.LayoutParams(dp(52), ViewGroup.LayoutParams.WRAP_CONTENT));
        opacityBlock.addView(opacityRow, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        touchOpacityBar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar seekBar, int progress, boolean fromUser) {
                int v = 10 + progress;
                if (touchOpacityValue != null) touchOpacityValue.setText(v + "%");
                if (updatingUi || !fromUser) return;
                config.put("NX_TOUCH_OPACITY", String.valueOf(v));
            }
            @Override public void onStartTrackingTouch(SeekBar seekBar) {}
            @Override public void onStopTrackingTouch(SeekBar seekBar) {
                if (updatingUi) return;
                int v = 10 + seekBar.getProgress();
                config.put("NX_TOUCH_OPACITY", String.valueOf(v));
                save();
            }
        });
        touchBox.addView(opacityBlock);

        addSwitch(touchBox, t("Joystick fijo", "Fixed joystick"),
                t("El stick se queda donde lo colocaste; toca dos veces su lado izquierdo o derecho para hacer dash.",
                        "The stick stays where you placed it; tap its left or right side twice for a dash."),
                "NX_TOUCH_STICK_FIXED", "1", "0", "1", true);

        touchCard.addView(touchBox);

        Button moveBtn = button(t("Editar controles", "Edit controls"), false);
        moveBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                if (!hasAccess()) { askAccess(); return; }
                save();
                startActivity(new Intent(Launcher.this, ControlsEditor.class));
            }
        });
        addRow(touchCard, t("Botones y macros táctiles", "Touch buttons and macros"),
                t("Mueve y redimensiona cada pieza, borra o añade botones y crea macros (A+B en uno).",
                        "Move and resize each piece, delete or add buttons and make macros (A+B in one)."), moveBtn);
        touchPage.addView(touchCard);

        // ---- Música / OST personalizado ----
        settingsPage.addView(sectionTitle(t("Música / OST personalizado", "Music / Custom OST")));
        LinearLayout ostCard = card();
        addSwitch(ostCard, t("OST personalizado (pistas extra)", "Custom OST (extra tracks)"),
                t("MP3/WAV/HCA como pistas extra en el juego.", "MP3/WAV/HCA as extra in-game tracks."),
                "NX_OST_ENABLED", "1", "0", "0", true);
        ostSummary = new TextView(this);
        ostSummary.setTextColor(MUTED);
        ostSummary.setTextSize(12);
        ostSummary.setPadding(0, dp(2), 0, dp(4));
        ostCard.addView(ostSummary);
        LinearLayout ostButtons = new LinearLayout(this);
        ostButtons.setOrientation(LinearLayout.HORIZONTAL);
        ostButtons.setGravity(Gravity.CENTER_VERTICAL);
        ostButtons.setPadding(0, dp(2), 0, dp(6));
        Button addOstBtn = button(t("Añadir pista…", "Add track…"), false);
        addOstBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) {
                if (!hasAccess()) { askAccess(); return; }
                if (!dataDir().isDirectory()) {
                    tell(t("OST personalizado", "Custom OST"), t("Primero importa o copia los datos del juego.",
                            "Import or copy the game data first."));
                    return;
                }
                pick(PICK_OST, "*/*", true);
            }
        });
        Button clearOstBtn = button(t("Vaciar OST", "Clear OST"), false);
        clearOstBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { confirmClearOst(); }
        });
        LinearLayout.LayoutParams olp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT,
                ViewGroup.LayoutParams.WRAP_CONTENT);
        olp.rightMargin = dp(6);
        ostButtons.addView(addOstBtn, olp);
        ostButtons.addView(clearOstBtn, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        ostCard.addView(ostButtons);
        settingsPage.addView(ostCard);

        // ---- Online ----
        onlinePage.addView(sectionTitle(t("Online privado", "Private online")));
        LinearLayout onlineCard = card();
        onlineSummary = new TextView(this);
        addSummaryRow(onlineCard, t("Servidor NEX del juego (menú RED)", "Game NEX server (RED menu)"), onlineSummary,
                t("Configurar", "Configure"), new View.OnClickListener() {
                    @Override public void onClick(View v) { configureOnline(); }
                });
        accountSummary = new TextView(this);
        addSummaryRow(onlineCard, t("Cuenta del servidor", "Server account"), accountSummary,
                t("Cuenta", "Account"), new View.OnClickListener() {
                    @Override public void onClick(View v) { configureAccount(); }
                });
        LinearLayout cloudBlock = new LinearLayout(this);
        cloudBlock.setOrientation(LinearLayout.VERTICAL);
        cloudBlock.setPadding(0, dp(12), 0, dp(12));
        cloudBlock.addView(textColumn(t("Partida en la nube", "Cloud save"),
                t("Sube o restaura el guardado del usuario.", "Back up or restore the selected user's save.")));
        cloudSummary = labelView(t("Inicia sesión en la cuenta del servidor para usar la nube.",
                "Sign in to the server account to use cloud saves."), 13, MUTED);
        cloudSummary.setPadding(0, dp(4), 0, dp(8));
        cloudBlock.addView(cloudSummary);
        LinearLayout cloudButtons = new LinearLayout(this);
        cloudButtons.setOrientation(LinearLayout.HORIZONTAL);
        cloudUploadBtn = button(t("Subir partida", "Upload save"), false);
        cloudRestoreBtn = button(t("Restaurar", "Restore"), false);
        LinearLayout.LayoutParams clp1 = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1);
        clp1.setMargins(0, 0, dp(8), 0);
        cloudButtons.addView(cloudUploadBtn, clp1);
        cloudButtons.addView(cloudRestoreBtn, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        cloudUploadBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { cloudUpload(); }
        });
        cloudRestoreBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { cloudRestore(); }
        });
        cloudBlock.addView(cloudButtons);
        onlineCard.addView(cloudBlock);
        localUsersSummary = new TextView(this);
        addSummaryRow(onlineCard, t("Usuarios locales", "Local users"), localUsersSummary,
                t("Usuarios", "Users"), new View.OnClickListener() {
                    @Override public void onClick(View v) { configureUsers(); }
                });
        onlinePage.addView(onlineCard);

        // ---- Amigos ----
        onlinePage.addView(sectionTitle(t("Amigos", "Friends")));
        LinearLayout friendsCard = card();
        friendsSummary = new TextView(this);
        addSummaryRow(friendsCard, t("Amigos", "Friends"), friendsSummary,
                t("Gestionar", "Manage"), new View.OnClickListener() {
                    @Override public void onClick(View v) { openFriends(); }
                });
        onlinePage.addView(friendsCard);

        // ---- Sistema ----
        systemPage.addView(sectionTitle(t("Sistema", "System")));
        LinearLayout sysCard = card();
        driverName = labelView("", 12, MUTED);
        LinearLayout drvRight = new LinearLayout(this);
        drvRight.setOrientation(LinearLayout.HORIZONTAL);
        drvRight.setGravity(Gravity.CENTER_VERTICAL);
        Button drvImport = button(t("Importar", "Import"), false);
        Button drvRemove = button(t("Quitar", "Remove"), false);
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        blp.setMargins(dp(4), 0, 0, 0);
        drvRight.addView(drvImport, blp);
        LinearLayout.LayoutParams blp2 = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        blp2.setMargins(dp(4), 0, 0, 0);
        drvRight.addView(drvRemove, blp2);
        drvImport.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { pick(PICK_DRIVER, "*/*", false); }
        });
        drvRemove.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { removeDriver(); }
        });
        LinearLayout drvRow = new LinearLayout(this);
        drvRow.setOrientation(LinearLayout.HORIZONTAL);
        drvRow.setGravity(Gravity.CENTER_VERTICAL);
        drvRow.setPadding(0, dp(8), 0, dp(8));
        LinearLayout drvText = textColumn(t("Driver de GPU", "GPU driver"),
                t("Usa el driver del sistema o importa uno personalizado (p. ej. Turnip).",
                        "Use the system driver or import a custom one (e.g. Turnip)."));
        drvText.addView(driverName);
        drvRow.addView(drvText, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1));
        drvRow.addView(drvRight);
        sysCard.addView(drvRow);
        showDriver();

        Button iconBtn = button(t("Elegir imagen", "Choose picture"), false);
        iconBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { pick(PICK_ICON, "image/*", false); }
        });
        addRow(sysCard, t("Icono de acceso directo", "Home shortcut icon"),
                t("Crea un acceso directo en la pantalla de inicio con tu imagen.", "Make a home screen shortcut with your picture."),
                iconBtn);

        Button logBtn = button(t("Exportar registros", "Export logs"), false);
        logBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { exportLogs(); }
        });
        addRow(sysCard, t("Registros de errores", "Debug logs"),
                t("Guarda logcat + nx.log en Descargas.", "Saves logcat + nx.log to Downloads."), logBtn);

        Button updateAppBtn = button(t("Buscar actualización", "Check for updates"), false);
        updateAppBtn.setOnClickListener(new View.OnClickListener() {
            @Override public void onClick(View v) { checkForUpdates(true); }
        });
        addRow(sysCard, t("Actualización de la app", "App update"),
                t("Versión " + APP_VERSION + " · detecta y descarga nuevas releases de GitHub.",
                        "Version " + APP_VERSION + " · detects and downloads new GitHub releases."), updateAppBtn);
        systemPage.addView(sysCard);

        LinearLayout rootWrap = new LinearLayout(this);
        rootWrap.setOrientation(LinearLayout.VERTICAL);
        rootWrap.addView(scroll, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));
        root.addView(rootWrap, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1));
        setContentView(shell);
    }

    boolean cloudGameRunning = false;

    @Override
    protected void onResume() {
        super.onResume();
        hideSystemBars();
        refresh();
        if (cloudGameRunning) {
            cloudGameRunning = false;
            try {
                final List<LocalUser> users = readLocalUsers();
                final String folder = users.isEmpty() ? "save" : users.get(selectedLocalUserIndex(users)).saveFolder();
                final String token = prefs().getString("nex_account_token", "").trim();
                final String pid = prefs().getString("nex_account_pid", "").trim();
                final String server = prefs().getString("nex_server", DEFAULT_NEX_SERVER).trim();
                if (!token.isEmpty() && !pid.isEmpty()) {
                    final File dir = dataDir();
                    final SharedPreferences sp = getSharedPreferences("game", MODE_PRIVATE);
                    new Thread(() -> CloudSave.syncAfter(dir, server, token, pid, folder, sp), "p4au-cloud-save").start();
                }
            } catch (Exception ignored) {
            }
        }
    }

    // What the play button checks first (access, game file, keys, preparation); false when it started one of those.
    boolean readyToPlay() {
        if (!hasAccess()) {
            askAccess();
            return false;
        }
        if (gameUri() != null) {
            if (updateUri() == null || !updateReadable()) pick(PICK_UPDATE, "*/*", false);
            else if (!hasKeys()) pick(PICK_KEYS, "*/*", true);
            else if (!prepared()) prepare();
            else return true;
            return false;
        }
        if (!hasData()) {
            pick(PICK_GAME, "*/*", false);
            return false;
        }
        return true;
    }

    // Starts the game.
    void launch() {
        if (gameUri() != null && !openGameForRuntime()) {
            tell(t("No se pudo abrir el juego", "The game could not be opened"), gameName());
            return;
        }
        save();
        setOnlineEnv();
        try {
            final List<LocalUser> users = readLocalUsers();
            final String folder = users.isEmpty() ? "save" : users.get(selectedLocalUserIndex(users)).saveFolder();
            final String token = prefs().getString("nex_account_token", "").trim();
            final String pid = prefs().getString("nex_account_pid", "").trim();
            final String server = prefs().getString("nex_server", DEFAULT_NEX_SERVER).trim();
            final File dir = dataDir();
            final SharedPreferences sp = getSharedPreferences("game", MODE_PRIVATE);
            cloudGameRunning = true;
            if (!token.isEmpty() && !pid.isEmpty()) {
                new Thread(() -> {
                    CloudSave.syncBefore(dir, server, token, pid, folder, sp);
                    runOnUiThread(() -> startActivity(new Intent(Launcher.this, android.app.NativeActivity.class)));
                }, "p4au-cloud-save").start();
                return;
            }
        } catch (Exception ignored) {
        }
        startActivity(new Intent(Launcher.this, android.app.NativeActivity.class));
    }

    String displayName(Uri uri) {
        try (android.database.Cursor c = getContentResolver().query(uri, null, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                int nameIndex = c.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                if (nameIndex >= 0) return c.getString(nameIndex);
            }
        } catch (Exception ignored) {
        }
        String last = uri.getLastPathSegment();
        return last == null ? "game.nsp" : last.substring(last.lastIndexOf('/') + 1);
    }

    void syncUi() {
        updatingUi = true;
        try {
            boolean perf = perfModeOn();
            if (perfSwitch != null) perfSwitch.setChecked(perf);
            if (sceneScaleBlock != null) sceneScaleBlock.setVisibility(perf ? View.VISIBLE : View.GONE);
            if (perfNote != null) {
                String scaleLabel = sceneScalePref().equals("0.5") ? "50%"
                        : sceneScalePref().equals("0.6") ? "60%"
                        : sceneScalePref().equals("0.75") ? "75%" : "100%";
                perfNote.setText(perf
                        ? t("Activo · 3D " + scaleLabel + " · pantalla " + screenResolution(),
                            "On · 3D " + scaleLabel + " · screen " + screenResolution())
                        : t("Desactivado · calidad original (3D 100%) · pantalla " + screenResolution(),
                            "Off · original quality (3D 100%) · screen " + screenResolution()));
            }
            for (SwitchRow r : switchRows) r.view.setChecked(r.isOn(config));
            if (touchOptions != null) {
                String ts = config.containsKey("NX_TOUCH_SHOW") ? config.get("NX_TOUCH_SHOW") : "1";
                touchOptions.setVisibility("1".equals(ts) ? View.VISIBLE : View.GONE);
            }
            if (touchOpacityBar != null) {
                int op = 85;
                try {
                    op = Integer.parseInt(config.get("NX_TOUCH_OPACITY"));
                } catch (Exception ignored) {
                }
                op = Math.max(10, Math.min(100, op));
                touchOpacityBar.setProgress(op - 10);
                if (touchOpacityValue != null) touchOpacityValue.setText(op + "%");
            }
            if (ostSummary != null) {
                File ostDir = new File(dataDir(), "custom_ost");
                File[] tracks = ostDir.listFiles();
                int count = 0;
                if (tracks != null) for (File f : tracks) {
                    String n = f.getName().toLowerCase(Locale.ROOT);
                    if (f.isFile() && (n.endsWith(".mp3") || n.endsWith(".wav") || n.endsWith(".hca"))) count++;
                }
                ostSummary.setText(count > 0
                        ? t(count + " pista(s) en ", count + " track(s) in ") + ostDir.getPath()
                        : t("Sin pistas: pulsa «Añadir pista…» (carpeta ", "No tracks: tap «Add track…» (folder ")
                                + ostDir.getPath() + ")");
            }
            for (ChoiceRow cr : choiceBlocks) {
                String cur = choiceCurrent(cr.key);
                for (int i = 0; i < cr.buttons.size(); i++)
                    styleChip(cr.buttons.get(i), cr.values[i].equals(cur));
            }
            if (gameSummary != null) {
                String gn = gameName();
                gameSummary.setText(gn == null || gn.isEmpty() ? t("Sin archivo seleccionado", "No file selected") : gn);
            }
            if (updateSummary != null) {
                String un = updateName();
                updateSummary.setText(un == null || un.isEmpty() ? t("Falta la actualización 1.0.2",
                        "Update 1.0.2 missing") : un);
            }
            if (keysSummary != null)
                keysSummary.setText(hasKeys() ? t("prod.keys cargado", "prod.keys loaded") : t("Falta prod.keys", "prod.keys missing"));
            if (onlineSummary != null) {
                String srv = prefs().getString("nex_server", DEFAULT_NEX_SERVER).trim();
                onlineSummary.setText(srv.isEmpty()
                        ? t("Offline (sin servidor configurado)", "Offline (no server configured)")
                        : t("Servidor: ", "Server: ") + srv);
            }
            if (localUsersSummary != null) {
                List<LocalUser> localUsers = readLocalUsers();
                if (localUsers.isEmpty()) {
                    localUsersSummary.setText(t("Sin perfiles · se creará uno por defecto",
                            "No profiles · a default one will be created"));
                } else {
                    int li = selectedLocalUserIndex(localUsers);
                    localUsersSummary.setText((li + 1) + "/" + localUsers.size() + " · " + localUsers.get(li).nick);
                }
            }
            if (accountSummary != null) {
                String accPid = prefs().getString("nex_account_pid", "").trim();
                String accNick = prefs().getString("nex_account_nickname", "").trim();
                String accUser = prefs().getString("nex_account_username", "").trim();
                if (accPid.isEmpty()) {
                    accountSummary.setText(t("Sin iniciar · PID genérico local", "Not signed in · local generic PID"));
                } else {
                    accountSummary.setText((accNick.isEmpty() ? accUser : accNick) + " · PID " + accPid);
                }
            }
            if (cloudSummary != null && !cloudBusy) {
                String tok = cloudToken();
                if (lastCloudToken == null || !lastCloudToken.equals(tok)) refreshCloudSummary();
            }
            if (friendsSummary != null) {
                String tok = cloudToken();
                if (lastFriendsToken == null || !lastFriendsToken.equals(tok)) refreshFriendsSummary();
            }
            showDriver();
        } finally {
            updatingUi = false;
        }
    }

    void refresh() {
        load();
        syncUi();
        if (!hasAccess()) {
            status.setText(t("Hace falta el permiso de acceso a todos los archivos para leer los datos del juego.",
                    "All-files access is needed to read the game data."));
            play.setText(t("Dar permiso", "Grant access"));
        } else if (gameUri() != null && !gameReadable()) {
            status.setText(t("No se puede leer el archivo del juego seleccionado: ", "Selected game file cannot be read: ") + gameName());
            play.setText(t("Elegir juego", "Choose game"));
        } else if (gameUri() != null && (updateUri() == null || !updateReadable())) {
            status.setText(t("Falta la actualización 1.0.2 (.nsp / .xci). Elígela para poder preparar el juego.",
                    "Update 1.0.2 (.nsp / .xci) is missing. Choose it to prepare the game."));
            play.setText(t("Elegir update", "Choose update"));
        } else if (gameUri() != null && !hasKeys()) {
            status.setText(t("Falta prod.keys para preparar el juego.", "prod.keys is needed to prepare the game."));
            play.setText(t("Elegir prod.keys", "Choose prod.keys"));
        } else if (gameUri() != null && !prepared()) {
            status.setText(t("Juego listo para preparar: ", "Game ready to prepare: ") + gameName());
            play.setText(t("Preparar y Jugar", "Prepare & Play"));
        } else if (!hasData()) {
            if (gameUri() == null && dataDir().exists() && !hasFolderData() && (new File(dataDir(), "analysis").exists() || new File(dataDir(), "extract").exists() || new File(dataDir(), "spirv").exists())) {
                status.setText(t("Falta la carpeta exefs (main y sdk) en Almacenamiento interno/" + DATA + " para la versión NCE.",
                        "Missing exefs folder (main and sdk) in Internal storage/" + DATA + " for the NCE version."));
            } else {
                status.setText(t("Elige el archivo .nsp / .xci de tu juego para prepararlo directamente en el teléfono.",
                        "Choose your game's .nsp / .xci to prepare it directly on device."));
            }
            play.setText(t("Elegir juego", "Choose game"));
        } else {
            status.setText(t("Datos listos: ", "Data ready: ") + (gameUri() != null ? gameName() : dataDir().getPath()));
            play.setText(t("Jugar", "Play"));
        }
    }

    void tell(String title, String message) {
        new AlertDialog.Builder(this).setTitle(title).setMessage(message).setPositiveButton("OK", null).show();
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        if (result != RESULT_OK || data == null) return;
        if (request == PICK_GAME && data.getData() != null) {
            onGamePicked(data.getData());
            return;
        }
        if (request == PICK_UPDATE && data.getData() != null) {
            onUpdatePicked(data.getData());
            return;
        }
        if (request == PICK_KEYS) {
            onKeysPicked(data);
            return;
        }
        if (request == PICK_DRIVER && data.getData() != null) {
            importDriver(data.getData());
            return;
        }
        if (request == PICK_ICON && data.getData() != null) {
            onIconPicked(data.getData());
            return;
        }
        if (request == PICK_OST) {
            onOstPicked(data);
            return;
        }
        if (request == PREPARE) {
            refresh();
            return;
        }
    }

    void askAccess() {
        if (Build.VERSION.SDK_INT < 30) {
            requestPermissions(new String[] {
                    android.Manifest.permission.READ_EXTERNAL_STORAGE,
                    android.Manifest.permission.WRITE_EXTERNAL_STORAGE
            }, 100);
            return;
        }
        try {
            startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                    Uri.parse("package:" + getPackageName())));
        } catch (Exception e) {
            startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
        }
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        refresh();
    }

    static Map<String, String> readConfig(File f) {
        Map<String, String> out = new LinkedHashMap<>();
        if (!f.canRead()) return out;
        try (BufferedReader r = new BufferedReader(new FileReader(f))) {
            for (String line; (line = r.readLine()) != null; ) {
                line = line.trim();
                int eq = line.indexOf('=');
                if (eq > 0) out.put(line.substring(0, eq), line.substring(eq + 1));
            }
        } catch (Exception ignored) {
        }
        return out;
    }

    static boolean writeConfig(File f, Map<String, String> config) {
        try (FileWriter w = new FileWriter(f)) {
            for (Map.Entry<String, String> e : config.entrySet()) w.write(e.getKey() + "=" + e.getValue() + "\n");
            return true;
        } catch (Exception e) {
            return false;
        }
    }

    void load() {
        config.clear();
        config.putAll(readConfig(new File(dataDir(), "config.txt")));
        // Older builds defaulted NX_GAMEPAD_LAYOUT to a fixed 0 (Nintendo) or 1; follow the controller now.
        String layout = config.get("NX_GAMEPAD_LAYOUT");
        if ("0".equals(layout) || "1".equals(layout)) config.put("NX_GAMEPAD_LAYOUT", "auto");
    }

    // config.txt for the next start.
    void save() {
        if (!hasAccess() || !dataDir().isDirectory()) return;
        // Lines an earlier build with online play may have left.
        for (String k : new String[] {"net_host", "net_join", "net_wait_s", "net_port", "net_route", "net_delay"})
            config.remove(k);
        setDefault(config, "GRAPHICS", "high");
        setDefault(config, "NX_STRETCH", "0");
        setDefault(config, "NX_FRAMESKIP", "0");
        setDefault(config, "NX_SHOW_FPS", "0");
        setDefault(config, "NX_TOUCH_SHOW", "1");
        setDefault(config, "NX_TOUCH_HIDE", "0");
        setDefault(config, "NX_TOUCH_STYLE", "crt");
        setDefault(config, "NX_TOUCH_SIZE", "100");
        setDefault(config, "NX_TOUCH_OPACITY", "85");
        setDefault(config, "NX_TOUCH_STICK_FIXED", "1");
        setDefault(config, "NX_OST_ENABLED", "0");
        // Rollback RED stays disabled in the launcher for now (experimental); overwrite any old saved 1.
        config.put("NX_RED_ROLLBACK", "0");
        setDefault(config, "NX_GAMEPAD_LAYOUT", "auto");
        setDefault(config, "scene_scale_pref", "0.5");
        setDefault(config, "NX_PERF_MODE", perfModeOn() ? "1" : "0");

        final String prefScale = sceneScalePref();
        final boolean perf = perfModeOn();
        config.put("scene_scale_pref", prefScale);
        config.put("NX_PERF_MODE", perf ? "1" : "0");
        config.put("NX_SCENE_SCALE", perf ? prefScale : "1.0");

        final String res = screenResolution();
        config.put("resolution", res);
        config.put("NX_RES", res);
        config.put("NX_RENDER_RES", renderResolution(res));
        config.put("NX_HANDHELD", "1080p".equals(res) ? "0" : "1");

        for (String k : new String[] {"RENDER_SCALE", "NX_ANISO_MAX", "NX_LOD_BIAS", "NX_SHADOWS", "NX_DISABLE_BLOOM"})
            config.remove(k);
        final String preset = config.get("GRAPHICS");
        if ("low".equals(preset)) config.put("NX_LOD_BIAS", "1");
        else if ("medium".equals(preset)) config.put("NX_LOD_BIAS", "0.5");
        // P4AU's logic counts frames (a fighting game): always its own 60 fps, never capped lower.
        config.put("NX_FPS_CAP", "60");
        // Replay + present on their own thread: on the phone the game's render thread and the GPU both sit near
        // 16.5 ms/frame in performance mode; keeping NVN replay off the render thread lets them overlap and holds
        // 60 fps instead of swinging 52-56 (docs/nvn/SWITCHES.md, nvn_worker.cpp).
        config.put("NX_REPLAY_THREAD", "1");
        writeConfig(new File(dataDir(), "config.txt"), config);
    }
}
