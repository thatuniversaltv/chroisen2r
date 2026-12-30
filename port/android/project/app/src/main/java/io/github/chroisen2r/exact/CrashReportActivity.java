package io.github.chroisen2r.exact;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.widget.Toast;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/** holding CONTINUE on the title (port/mods/menu-title.c -> C2R_AndroidCrashReport in android-menu.c) opens
 *  this screen. The player picks where the ZIP goes; it gets the saves and the game logs, like 0.1.32's crash report.
 *  Nothing leaves the phone unless the player sends the file themselves. */
public final class CrashReportActivity extends Activity {
    private static final int PICK = 1;
    private static final long MAX_FILE = 32L << 20; // logs can get chunky; anything past 32 MB is skipped

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (state != null) return; // picker already up after a rotation
        String stamp = new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.US).format(new Date());
        Intent pick = new Intent(Intent.ACTION_CREATE_DOCUMENT)
                .addCategory(Intent.CATEGORY_OPENABLE)
                .setType("application/zip")
                .putExtra(Intent.EXTRA_TITLE, "chroisen2r-crash-" + stamp + ".zip");
        try {
            startActivityForResult(pick, PICK);
        } catch (RuntimeException e) {
            Toast.makeText(this, "No file picker available for the crash report", Toast.LENGTH_LONG).show();
            finish();
        }
    }

    @Override
    protected void onActivityResult(int request, int result, Intent data) {
        super.onActivityResult(request, result, data);
        Uri target = result == RESULT_OK && data != null ? data.getData() : null;
        if (request != PICK || target == null) {
            finish();
            return;
        }
        new Thread(() -> {
            String message;
            try (OutputStream out = getContentResolver().openOutputStream(target)) {
                if (out == null) throw new IOException("could not open the chosen file");
                int[] counts = write(out);
                message = "Crash report saved (" + counts[0] + " save file(s), " + counts[1]
                        + " log(s)). Send it with your report.";
            } catch (IOException | RuntimeException e) {
                message = "Crash report failed: " + e.getMessage();
            }
            String shown = message;
            runOnUiThread(() -> {
                Toast.makeText(this, shown, Toast.LENGTH_LONG).show();
                finish();
            });
        }, "c2r-crash-report").start();
    }

    private int[] write(OutputStream out) throws IOException {
        File files = getFilesDir();
        int[] counts = new int[2];
        try (ZipOutputStream zip = new ZipOutputStream(out)) {
            String version;
            try {
                version = getPackageManager().getPackageInfo(getPackageName(), 0).versionName;
            } catch (Exception e) {
                version = "unknown";
            }
            String report = "Chroisen2R crash report\nversion: " + version + "\ncreated: " + new Date()
                    + "\nandroid: " + Build.VERSION.RELEASE + " (API " + Build.VERSION.SDK_INT + ")\ndevice: "
                    + Build.MANUFACTURER + " " + Build.MODEL + "\n";
            zip.putNextEntry(new ZipEntry("report.txt"));
            zip.write(report.getBytes(StandardCharsets.UTF_8));
            zip.closeEntry();
            counts[0] = add(zip, new File(files, "saves"), "saves/");
            counts[1] = add(zip, new File(files, "logs"), "logs/");
        }
        return counts;
    }

    private static int add(ZipOutputStream zip, File dir, String prefix) throws IOException {
        File[] list = dir.listFiles();
        if (list == null) return 0;
        int n = 0;
        byte[] buffer = new byte[64 << 10];
        for (File f : list) {
            if (f.getName().startsWith(".") || java.nio.file.Files.isSymbolicLink(f.toPath())) continue;
            if (f.isDirectory()) {
                n += add(zip, f, prefix + f.getName() + "/");
                continue;
            }
            if (!f.isFile() || f.length() > MAX_FILE || f.getName().endsWith(".tmp") || f.getName().startsWith(".")) continue;
            zip.putNextEntry(new ZipEntry(prefix + f.getName()));
            try (InputStream in = new FileInputStream(f)) {
                for (int r; (r = in.read(buffer)) > 0; ) zip.write(buffer, 0, r);
            }
            zip.closeEntry();
            n++;
        }
        return n;
    }
}
