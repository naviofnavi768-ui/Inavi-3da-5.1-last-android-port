package com.thinkware.sundo.inavi3d.port;

import android.Manifest;
import android.app.Activity;
import android.app.AlertDialog;
import android.content.DialogInterface;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.net.Uri;
import android.os.Build;
import android.provider.Settings;
import android.widget.Toast;

import java.util.ArrayList;
import java.util.List;

/**
 * Launcher entry added by the port.
 *
 * The app dates from 2011 and takes every permission in its manifest for granted. Since Android 6
 * they have to be requested at run time; without them the map files cannot be opened and the GPS
 * request throws. This screen asks for them, then opens the original main activity.
 */
public class StartActivity extends Activity {
    private static final String MAIN = "com.thinkware.sundo.inavi3d.INavi3DActivity";
    private static final String STORAGE = Manifest.permission.READ_EXTERNAL_STORAGE;
    private static final String LOCATION = Manifest.permission.ACCESS_FINE_LOCATION;

    private static final String[] PERMISSIONS = {
        STORAGE,
        Manifest.permission.WRITE_EXTERNAL_STORAGE,
        LOCATION,
        Manifest.permission.ACCESS_COARSE_LOCATION,
    };

    private boolean asked;
    private AlertDialog explanation;

    /** Runs on launch, after the system permission dialog closes, and on return from settings. */
    @Override
    protected void onResume() {
        super.onResume();
        String[] missing = missing();
        if (missing.length == 0 || (asked && granted(STORAGE))) {
            openMap();
        } else if (!asked) {
            asked = true;
            requestPermissions(missing, 0);
        } else if (explanation == null || !explanation.isShowing()) {
            explainStorage();
        }
    }

    private void openMap() {
        if (!granted(LOCATION)) {
            Toast.makeText(this, "위치 권한이 없어 현재 위치를 표시할 수 없습니다.", Toast.LENGTH_LONG).show();
        }
        startActivity(new Intent(Intent.ACTION_MAIN).setClassName(this, MAIN));
        finish();
    }

    private void explainStorage() {
        explanation = new AlertDialog.Builder(this, android.R.style.Theme_Material_Light_Dialog_Alert)
            .setTitle("아이나비")
            .setMessage("지도 파일(inavi3d 폴더)을 읽으려면 저장소 권한이 필요합니다.\n"
                + "설정 화면의 '권한'에서 파일(사진 및 동영상, 음악 및 오디오)을 허용해 주세요.")
            .setCancelable(false)
            .setPositiveButton("설정 열기", new DialogInterface.OnClickListener() {
                @Override
                public void onClick(DialogInterface dialog, int which) {
                    startActivity(new Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS,
                        Uri.fromParts("package", getPackageName(), null)));
                }
            })
            .setNegativeButton("종료", new DialogInterface.OnClickListener() {
                @Override
                public void onClick(DialogInterface dialog, int which) {
                    finish();
                }
            })
            .show();
    }

    private String[] missing() {
        List<String> list = new ArrayList<String>();
        for (String p : PERMISSIONS) {
            if (!granted(p)) {
                list.add(p);
            }
        }
        return list.toArray(new String[0]);
    }

    private boolean granted(String permission) {
        return Build.VERSION.SDK_INT < 23
            || checkSelfPermission(permission) == PackageManager.PERMISSION_GRANTED;
    }
}
