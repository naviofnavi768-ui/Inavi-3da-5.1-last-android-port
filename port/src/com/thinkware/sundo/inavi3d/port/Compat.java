package com.thinkware.sundo.inavi3d.port;

import android.Manifest;
import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.location.LocationManager;
import android.os.Build;
import android.util.Log;
import android.widget.Toast;

import javax.microedition.khronos.egl.EGL10;
import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.egl.EGLDisplay;

import java.io.DataInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;

/** Stand-ins for calls that current Android versions reject. The patched smali calls these. */
public final class Compat {
    private static final String TAG = "inavi3d_port";

    /**
     * Files the native start-up reads without checking that they are there; it crashes when one is
     * missing. The app reports or skips every other missing file by itself.
     */
    private static final String VERSION_FILE = "mapdata/MapVer.txt";
    private static final String[] MAP_FILES = {
        "res/InaviMainConfig.bin", VERSION_FILE, "mapdata/3d/ygo550.ttf", "mapdata/mrdata/mrmanage.bin",
    };
    /** Error code next to the app's own 201 (no map) and 202 (no SD card). */
    private static final int MAP_UNUSABLE = 290;
    private static String problem;

    private Compat() {
    }

    /** MODE_WORLD_READABLE throws since targetSdk 24, so the requested mode is ignored. */
    public static SharedPreferences preferences(Context context, String name, int mode) {
        return context.getSharedPreferences(name, Context.MODE_PRIVATE);
    }

    /**
     * Service intents must name the receiving app since targetSdk 21. Our own service comes first,
     * then a companion app if one is installed; otherwise the intent simply matches nothing.
     */
    public static void explicitService(Context context, Intent intent) {
        if (intent.getComponent() != null || intent.getPackage() != null) {
            return;
        }
        PackageManager pm = context.getPackageManager();
        String own = context.getPackageName();
        if (pm.resolveService(intent.setPackage(own), 0) != null) {
            return;
        }
        ResolveInfo other = pm.resolveService(intent.setPackage(null), 0);
        intent.setPackage(other != null ? other.serviceInfo.packageName : own);
    }

    /** The network screens belong to Thinkware's own devices and do not exist anywhere else. */
    public static void startActivity(Activity activity, Intent intent) {
        try {
            activity.startActivity(intent);
        } catch (ActivityNotFoundException e) {
            Log.w(TAG, "no such screen on this device: " + intent);
            Toast.makeText(activity, "인터넷 연결을 확인해 주세요.", Toast.LENGTH_LONG).show();
        }
    }

    /** Runs after the app found its map folder. Returns 0 or an error code for errorMessage(). */
    public static int checkMap(String root) {
        for (String name : MAP_FILES) {
            File file = new File(root, name);
            try {
                DataInputStream in = new DataInputStream(new FileInputStream(file));
                try {
                    byte[] start = new byte[(int) Math.min(file.length(), 1024)];
                    in.readFully(start);
                    if (start.length == 0 || (name.equals(VERSION_FILE) && !approvalLines(start))) {
                        throw new IOException("unexpected content");
                    }
                } finally {
                    in.close();
                }
            } catch (IOException e) {
                Log.e(TAG, "map file not usable: " + file, e);
                problem = "지도 파일이 없거나 읽을 수 없습니다.\n\n" + file
                    + "\n\n지도가 모두 복사되었는지, 저장소 권한이 허용되어 있는지 확인해 주세요.";
                return MAP_UNUSABLE;
            }
        }
        // The native start-up also crashes when it cannot create its list of recent destinations.
        // It spells the folder in lower case, the app has just created "iNaviData": the same folder
        // on shared storage, which normally ignores case.
        File data = new File(root, "inavidata");
        data.mkdir();
        try {
            File.createTempFile("port", null, data).delete();
        } catch (IOException e) {
            Log.e(TAG, "map folder not writable: " + data, e);
            problem = "지도 폴더에 저장할 수 없습니다.\n\n" + data
                + "\n\n저장소 권한이 허용되어 있는지, 저장 공간이 남아 있는지 확인해 주세요.";
            return MAP_UNUSABLE;
        }
        return 0;
    }

    /**
     * The intro screen shows the first two lines, "대한측량협회 심사필(...)" and the one after it. The
     * native parser aborts unless the text starts like that and goes on for two bytes after the ")".
     */
    private static boolean approvalLines(byte[] bytes) throws IOException {
        String text = new String(bytes, "ISO-8859-1"); // one char per byte, as the native code counts
        String start = new String("대한측량협회".getBytes("EUC-KR"), "ISO-8859-1");
        int first = text.indexOf("\r\n");
        int second = first < 0 ? -1 : text.indexOf("\r\n", first + 2);
        String lines = second < 0 ? text : text.substring(0, second);
        return lines.startsWith(start) && lines.indexOf(')') + 3 <= lines.length();
    }

    public static String errorMessage(int code, String original) {
        return code == MAP_UNUSABLE ? problem : original;
    }

    /** Location permission refused, or a device without GPS. The map still works without it. */
    public static void locationUnavailable(RuntimeException e) {
        Log.w(TAG, "GPS not available", e);
    }

    /** Replaces the app's look into the setting "location_providers_allowed", which Android 17 has deleted. */
    public static boolean providerEnabled(Context context, String provider) {
        LocationManager manager = (LocationManager) context.getSystemService(Context.LOCATION_SERVICE);
        return manager != null && manager.isProviderEnabled(provider);
    }

    /** Asks for the camera only when lane departure warning is switched on. */
    public static boolean cameraAllowed(Context context) {
        if (Build.VERSION.SDK_INT < 23
                || context.checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED) {
            return true;
        }
        if (context instanceof Activity) {
            ((Activity) context).requestPermissions(new String[] {Manifest.permission.CAMERA}, 0);
        }
        Toast.makeText(context, "카메라 권한을 허용한 뒤 기능을 다시 켜 주세요.", Toast.LENGTH_LONG).show();
        return false;
    }

    /**
     * The original asks for a 24-bit depth buffer with 4x antialiasing only and gives up otherwise.
     * Used when the graphics driver has no such configuration.
     */
    public static EGLConfig fallbackConfig(EGL10 egl, EGLDisplay display) {
        for (int depth : new int[] {24, 16}) {
            int[] wanted = {EGL10.EGL_DEPTH_SIZE, depth, EGL10.EGL_NONE};
            EGLConfig[] found = new EGLConfig[1];
            int[] count = new int[1];
            if (egl.eglChooseConfig(display, wanted, found, 1, count) && count[0] > 0) {
                return found[0];
            }
        }
        return null;
    }

    public static void cameraFailed(Context context, RuntimeException e) {
        Log.w(TAG, "camera preview failed", e);
        Toast.makeText(context, "이 기기의 카메라에서는 차선이탈 경고를 사용할 수 없습니다.", Toast.LENGTH_LONG).show();
    }

    /** Loads the PVRTC software decoder and hooks glCompressedTexImage2D in libInavi3D.so. */
    public static void loadPvrtcCompat() {
        try {
            System.loadLibrary("pvrtc_compat");
            initPvrtcCompat();
        } catch (UnsatisfiedLinkError e) {
            Log.w(TAG, "PVRTC compat unavailable: " + e.getMessage());
        }
    }

    private static native void initPvrtcCompat();
}
