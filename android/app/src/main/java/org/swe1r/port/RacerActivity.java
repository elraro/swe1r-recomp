package org.swe1r.port;

import android.Manifest;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.util.Log;

import java.io.File;

import org.libsdl.app.SDLActivity;

/**
 * The game's activity: SDL's, loading libSDL3.so and the port's libmain.so (SDL_main in
 * src/Port/port_main.c).
 *
 * The game data is read from the app's own folder on shared storage or, failing that, from the
 * SWE1R folder at the top of shared storage, which needs the storage permission ("All files
 * access" from Android 11). It is asked for only when the app's own folder has no game data.
 */
public class RacerActivity extends SDLActivity {
    private static final String TAG = "swe1r";

    @Override
    protected String[] getLibraries() {
        return new String[] { "SDL3", "main" };
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        requestStorageAccessIfNeeded();
    }

    private void requestStorageAccessIfNeeded() {
        File own = getExternalFilesDir(null);
        if (own != null && new File(own, "data").isDirectory()) {
            return;
        }
        if (Build.VERSION.SDK_INT >= 30) {
            if (Environment.isExternalStorageManager()) {
                return;
            }
            try {
                startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                        Uri.parse("package:" + getPackageName())));
            } catch (Exception e) {
                try {
                    startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
                } catch (Exception e2) {
                    Log.w(TAG, "no settings screen for all files access", e2);
                }
            }
        } else if (Build.VERSION.SDK_INT >= 23) {
            if (checkSelfPermission(Manifest.permission.WRITE_EXTERNAL_STORAGE) != PackageManager.PERMISSION_GRANTED) {
                requestPermissions(new String[] {
                        Manifest.permission.READ_EXTERNAL_STORAGE,
                        Manifest.permission.WRITE_EXTERNAL_STORAGE }, 1);
            }
        }
    }
}
