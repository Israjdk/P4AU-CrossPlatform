package io.github.p4aurecomp;

import android.content.SharedPreferences;

import org.json.JSONObject;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.List;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;
import java.util.zip.ZipOutputStream;

// Cloud saves: the selected local user's save folder is archived as a zip and stored in the account on the NEX server.
final class CloudSave {
    private CloudSave() {}

    private static String baseUrl(String server) {
        String s = server == null ? "" : server.trim();
        if (s.isEmpty()) return "";
        if (!s.startsWith("http://") && !s.startsWith("https://")) s = "http://" + s;
        while (s.endsWith("/")) s = s.substring(0, s.length() - 1);
        return s;
    }

    private static List<File> filesOf(File root) {
        List<File> out = new ArrayList<>();
        collect(root, out);
        final String base = root.getAbsolutePath();
        Collections.sort(out, new Comparator<File>() {
            @Override public int compare(File a, File b) {
                return a.getAbsolutePath().substring(base.length()).compareTo(b.getAbsolutePath().substring(base.length()));
            }
        });
        return out;
    }

    private static void collect(File dir, List<File> out) {
        if (dir == null || !dir.isDirectory()) return;
        File[] kids = dir.listFiles();
        if (kids == null) return;
        for (File f : kids) {
            if (f.isDirectory()) collect(f, out);
            else if (f.isFile()) out.add(f);
        }
    }

    private static byte[] readAll(InputStream in) throws IOException {
        try (InputStream is = in) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[16384];
            int n;
            while ((n = is.read(buf)) >= 0) out.write(buf, 0, n);
            return out.toByteArray();
        }
    }

    static String hashDir(File dir) {
        try {
            if (dir == null || !dir.isDirectory()) return "";
            List<File> files = filesOf(dir);
            if (files.isEmpty()) return "";
            String base = dir.getAbsolutePath();
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            for (File f : files) {
                String rel = f.getAbsolutePath().substring(base.length() + 1).replace(File.separatorChar, '/');
                md.update(rel.getBytes(StandardCharsets.UTF_8));
                md.update((byte) 0);
                byte[] data = readAll(new FileInputStream(f));
                md.update(ByteBuffer.allocate(8).order(ByteOrder.LITTLE_ENDIAN).putLong(data.length).array());
                md.update(data);
            }
            byte[] d = md.digest();
            StringBuilder sb = new StringBuilder();
            for (byte b : d) sb.append(String.format("%02x", b & 0xff));
            return sb.toString();
        } catch (Exception e) {
            return "";
        }
    }

    private static byte[] buildZip(File dir) throws IOException {
        ByteArrayOutputStream bos = new ByteArrayOutputStream();
        String base = dir.getAbsolutePath();
        try (ZipOutputStream zos = new ZipOutputStream(bos)) {
            for (File f : filesOf(dir)) {
                String rel = f.getAbsolutePath().substring(base.length() + 1).replace(File.separatorChar, '/');
                ZipEntry ze = new ZipEntry(rel);
                ze.setTime(946684800000L);
                zos.putNextEntry(ze);
                try (InputStream is = new FileInputStream(f)) {
                    byte[] buf = new byte[16384];
                    int n;
                    while ((n = is.read(buf)) >= 0) zos.write(buf, 0, n);
                }
                zos.closeEntry();
            }
        }
        return bos.toByteArray();
    }

    private static void extractZip(byte[] data, File saveDir) throws IOException {
        if (saveDir.exists()) deleteTree(saveDir);
        if (!saveDir.mkdirs() && !saveDir.isDirectory()) throw new IOException("no se pudo crear la carpeta de guardado");
        String root = saveDir.getCanonicalPath() + File.separator;
        try (ZipInputStream zis = new ZipInputStream(new ByteArrayInputStream(data))) {
            ZipEntry ze;
            while ((ze = zis.getNextEntry()) != null) {
                if (ze.isDirectory()) continue;
                String rel = ze.getName().replace('\\', '/');
                if (rel.startsWith("/")) throw new IOException("ruta inválida");
                String[] parts = rel.split("/");
                for (String p : parts) {
                    if (p.isEmpty() || p.equals(".") || p.equals("..")) throw new IOException("ruta inválida");
                }
                File target = new File(saveDir, rel.replace('/', File.separatorChar));
                String canon = target.getCanonicalPath();
                if (!canon.startsWith(root)) throw new IOException("ruta inválida");
                File parent = target.getParentFile();
                if (parent != null && !parent.isDirectory() && !parent.mkdirs()) throw new IOException("no se pudo crear carpeta");
                try (OutputStream os = new FileOutputStream(target)) {
                    byte[] buf = new byte[16384];
                    int n;
                    while ((n = zis.read(buf)) >= 0) os.write(buf, 0, n);
                }
            }
        }
    }

    private static void deleteTree(File f) {
        if (f == null || !f.exists()) return;
        File[] kids = f.listFiles();
        if (kids != null) for (File k : kids) deleteTree(k);
        f.delete();
    }

    private static String requestText(String url, String method, String token, byte[] body, String contentType) throws Exception {
        HttpURLConnection conn = (HttpURLConnection) new URL(url).openConnection();
        try {
            conn.setRequestMethod(method);
            conn.setConnectTimeout(8000);
            conn.setReadTimeout(20000);
            conn.setRequestProperty("Authorization", "Bearer " + token);
            if (body != null) {
                conn.setDoOutput(true);
                conn.setRequestProperty("Content-Type", contentType);
                conn.setFixedLengthStreamingMode(body.length);
                try (OutputStream os = conn.getOutputStream()) { os.write(body); }
            }
            int code = conn.getResponseCode();
            InputStream in = code >= 400 ? conn.getErrorStream() : conn.getInputStream();
            String text = in == null ? "" : new String(readAll(in), StandardCharsets.UTF_8);
            if (code != 200) throw new IOException("HTTP " + code + ": " + text);
            return text;
        } finally {
            conn.disconnect();
        }
    }

    private static byte[] requestBytes(String url, String token) throws Exception {
        HttpURLConnection conn = (HttpURLConnection) new URL(url).openConnection();
        try {
            conn.setRequestMethod("GET");
            conn.setConnectTimeout(8000);
            conn.setReadTimeout(20000);
            conn.setRequestProperty("Authorization", "Bearer " + token);
            int code = conn.getResponseCode();
            if (code != 200) throw new IOException("HTTP " + code);
            return readAll(conn.getInputStream());
        } finally {
            conn.disconnect();
        }
    }

    private static void upload(File saveDir, String server, String token, String localHash, SharedPreferences prefs, String key) throws Exception {
        byte[] zip = buildZip(saveDir);
        String text = requestText(baseUrl(server) + "/api/account/save", "POST", token, zip, "application/octet-stream");
        JSONObject obj = new JSONObject(text);
        if (!obj.optBoolean("ok", false)) throw new IOException("servidor rechazó el guardado");
        prefs.edit().putString(key + "_local", localHash)
                .putString(key + "_server", obj.optString("sha256", "")).commit();
    }

    static void syncBefore(File dataDir, String server, String token, String pid, String saveFolder, SharedPreferences prefs) {
        if (token == null || token.isEmpty() || pid == null || pid.isEmpty() || saveFolder == null || saveFolder.isEmpty()) return;
        if (baseUrl(server).isEmpty()) return;
        try {
            File saveDir = new File(new File(dataDir, "user"), saveFolder);
            String key = "cloud_" + pid + "_" + saveFolder;
            String stateLocal = prefs.getString(key + "_local", "");
            String stateServer = prefs.getString(key + "_server", "");
            String metaText = requestText(baseUrl(server) + "/api/account/save", "GET", token, null, null);
            JSONObject meta = new JSONObject(metaText);
            if (!meta.optBoolean("ok", false)) return;
            boolean exists = meta.optBoolean("exists", false);
            String serverSha = meta.optString("sha256", "");
            String localHash = hashDir(saveDir);
            boolean localPresent = !localHash.isEmpty();
            if (localPresent && !localHash.equals(stateLocal)) {
                upload(saveDir, server, token, localHash, prefs, key);
            } else if (exists && (!serverSha.equals(stateServer) || !localPresent)) {
                byte[] data = requestBytes(baseUrl(server) + "/api/account/save/download", token);
                extractZip(data, saveDir);
                prefs.edit().putString(key + "_local", hashDir(saveDir))
                        .putString(key + "_server", serverSha).commit();
            } else if (localPresent && !exists) {
                upload(saveDir, server, token, localHash, prefs, key);
            }
        } catch (Exception ignored) {
            // cloud saves must never block playing
        }
    }

    static void syncAfter(File dataDir, String server, String token, String pid, String saveFolder, SharedPreferences prefs) {
        if (token == null || token.isEmpty() || pid == null || pid.isEmpty() || saveFolder == null || saveFolder.isEmpty()) return;
        if (baseUrl(server).isEmpty()) return;
        try {
            File saveDir = new File(new File(dataDir, "user"), saveFolder);
            String localHash = hashDir(saveDir);
            if (localHash.isEmpty()) return;
            String key = "cloud_" + pid + "_" + saveFolder;
            upload(saveDir, server, token, localHash, prefs, key);
        } catch (Exception ignored) {
            // best effort
        }
    }

    static String uploadNow(File dataDir, String server, String token, String pid, String saveFolder, SharedPreferences prefs) {
        if (token == null || token.isEmpty() || pid == null || pid.isEmpty())
            return "Inicia sesión en la cuenta del servidor para usar la nube.";
        if (baseUrl(server).isEmpty()) return "Configura el servidor NEX primero.";
        try {
            File saveDir = new File(new File(dataDir, "user"), saveFolder);
            String localHash = hashDir(saveDir);
            if (localHash.isEmpty()) return "No hay partida local guardada para este usuario.";
            String key = "cloud_" + pid + "_" + saveFolder;
            upload(saveDir, server, token, localHash, prefs, key);
            return "";
        } catch (Exception e) {
            return "No se pudo subir: " + e.getMessage();
        }
    }

    static String restoreNow(File dataDir, String server, String token, String pid, String saveFolder, SharedPreferences prefs) {
        if (token == null || token.isEmpty() || pid == null || pid.isEmpty())
            return "Inicia sesión en la cuenta del servidor para usar la nube.";
        if (baseUrl(server).isEmpty()) return "Configura el servidor NEX primero.";
        try {
            String metaText = requestText(baseUrl(server) + "/api/account/save", "GET", token, null, null);
            JSONObject meta = new JSONObject(metaText);
            if (!meta.optBoolean("ok", false)) return "El servidor rechazó la consulta.";
            if (!meta.optBoolean("exists", false)) return "No hay ninguna partida guardada en la nube.";
            byte[] data = requestBytes(baseUrl(server) + "/api/account/save/download", token);
            File saveDir = new File(new File(dataDir, "user"), saveFolder);
            extractZip(data, saveDir);
            String key = "cloud_" + pid + "_" + saveFolder;
            prefs.edit().putString(key + "_local", hashDir(saveDir))
                    .putString(key + "_server", meta.optString("sha256", "")).commit();
            return "";
        } catch (Exception e) {
            return "No se pudo restaurar: " + e.getMessage();
        }
    }

    static String metaSummary(String server, String token) {
        if (token == null || token.isEmpty()) return "Inicia sesión en la cuenta del servidor para usar la nube.";
        if (baseUrl(server).isEmpty()) return "Configura el servidor NEX primero.";
        try {
            String metaText = requestText(baseUrl(server) + "/api/account/save", "GET", token, null, null);
            JSONObject meta = new JSONObject(metaText);
            if (!meta.optBoolean("ok", false)) return "No se pudo consultar la nube.";
            if (!meta.optBoolean("exists", false)) return "Sin partida en la nube todavía.";
            long size = meta.optLong("size", 0);
            double updated = meta.optDouble("updated_at", 0);
            String when = "";
            if (updated > 0) {
                java.text.SimpleDateFormat fmt = new java.text.SimpleDateFormat("dd/MM/yyyy HH:mm",
                        java.util.Locale.getDefault());
                when = " · " + fmt.format(new java.util.Date((long)(updated * 1000)));
            }
            return "Nube: " + String.format(java.util.Locale.ROOT, "%.1f KB", size / 1024.0) + when;
        } catch (Exception e) {
            return "No se pudo consultar la nube: " + e.getMessage();
        }
    }
}
