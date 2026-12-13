package com.worickb.audioplayer;

import android.Manifest;
import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Insets;
import android.graphics.Paint;
import android.net.Uri;
import android.opengl.GLSurfaceView;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.view.MotionEvent;
import android.view.WindowInsets;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.ByteBuffer;

import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.opengles.GL10;

public class MainActivity extends Activity {

    private static final int TOUCH_DOWN = 0;
    private static final int TOUCH_UP   = 1;
    private static final int TOUCH_MOVE = 2;

    private KtuiGLSurfaceView glView;
    private int topInsetPx = 0;
    private int bottomInsetPx = 0;

    static {
        System.loadLibrary("audio_player");
    }

    public native void nativeInit(float density, String configPath);
    public native void nativeDestroy();
    public native void nativeResize(int w, int h, int topInset, int bottomInset);
    public native int nativeRender();
    public native void nativeTouch(int action, int x, int y);
    public native void nativeUpdateResult(String latestTag, String releaseUrl, boolean hasUpdate, boolean error);

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        Intent svc = new Intent(this, PlaybackService.class);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) startForegroundService(svc);
        else startService(svc);

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            if (checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
                requestPermissions(java.util.Collections.singletonList(Manifest.permission.POST_NOTIFICATIONS).toArray(new String[0]), 101);
            }
        }

        glView = new KtuiGLSurfaceView(this);
        setContentView(glView);

        glView.setOnApplyWindowInsetsListener((v, insets) -> {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                Insets sysBars = insets.getInsets(WindowInsets.Type.systemBars());
                topInsetPx = sysBars.top;
                bottomInsetPx = sysBars.bottom;
            } else {
                @SuppressWarnings("deprecation")
                int top = insets.getSystemWindowInsetTop();
                @SuppressWarnings("deprecation")
                int bottom = insets.getSystemWindowInsetBottom();
                topInsetPx = top;
                bottomInsetPx = bottom;
            }
            final int w = v.getWidth();
            final int h = v.getHeight();
            if (w > 0 && h > 0) {
                glView.queueEvent(() -> nativeResize(w, h, topInsetPx, bottomInsetPx));
                glView.requestRender();
            }
            return insets;
        });
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (glView != null) { glView.onResume(); glView.requestRender(); }
    }

    @Override
    protected void onPause() {
        if (glView != null) { glView.cancelPendingRedraw(); glView.onPause(); }
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        if (glView != null) glView.queueEvent(this::nativeDestroy);
        super.onDestroy();
    }

    public void requestRenderFromNative() {
        if (glView != null) glView.requestRender();
    }

    public byte[] renderGlyphRgbaFromNative(int codepoint, int cellSize) {
        if (codepoint <= 0 || cellSize <= 0) return null;
        Bitmap bmp = Bitmap.createBitmap(cellSize, cellSize, Bitmap.Config.ARGB_8888);
        bmp.eraseColor(Color.TRANSPARENT);

        Canvas canvas = new Canvas(bmp);
        Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
        paint.setColor(Color.WHITE);
        paint.setTextAlign(Paint.Align.CENTER);
        paint.setTextSize(cellSize * 0.78f);

        String glyph = new String(Character.toChars(codepoint));
        Paint.FontMetrics fm = paint.getFontMetrics();
        float baselineY = (cellSize - (fm.ascent + fm.descent)) * 0.5f;
        canvas.drawText(glyph, cellSize * 0.5f, baselineY, paint);

        ByteBuffer buf = ByteBuffer.allocate(cellSize * cellSize * 4);
        bmp.copyPixelsToBuffer(buf);
        bmp.recycle();
        return buf.array();
    }

    public void setIgnoreAudioFocusNative(boolean ignore) {
        PlaybackService svc = PlaybackService.getInstance();
        if (svc != null) svc.setIgnoreAudioFocus(ignore);
    }

    public void syncMediaNotification(String title, String artist, boolean playing, long posMs, long durMs, float speed, int repeatMode) {
        runOnUiThread(() -> {
            PlaybackService svc = PlaybackService.getInstance();
            if (svc != null) {
                svc.updateNotification(title, artist, playing, posMs, durMs, speed, repeatMode);
            }
        });
    }

    public boolean hasStoragePermission() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            return Environment.isExternalStorageManager();
        }
        return checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED;
    }

    public void openStoragePermission() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            try {
                Intent intent = new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION);
                intent.setData(Uri.parse("package:" + getPackageName()));
                startActivity(intent);
            } catch (Exception e) {
                startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
            }
        } else {
            requestPermissions(java.util.Collections.singletonList(Manifest.permission.READ_EXTERNAL_STORAGE).toArray(new String[0]), 100);
        }
    }

    public void openUrl(final String url) {
        runOnUiThread(() -> {
            try { startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url))); }
            catch (Exception ignored) {}
        });
    }

    public void checkGitHubUpdate(final String currentVersion) {
        new Thread(() -> {
            HttpURLConnection conn = null;
            try {
                String apiBase = "https://api." + "github.com";
                String webBase = "https://" + "github.com";
                URL url = new URL(apiBase + "/repos/worick-b/Audio-Player/releases/latest");
                conn = (HttpURLConnection) url.openConnection();
                conn.setRequestMethod("GET");
                conn.setRequestProperty("Accept", "application/vnd.github+json");
                conn.setConnectTimeout(7000);
                conn.setReadTimeout(7000);

                if (conn.getResponseCode() == 200) {
                    BufferedReader br = new BufferedReader(new InputStreamReader(conn.getInputStream()));
                    StringBuilder sb = new StringBuilder();
                    String line;
                    while ((line = br.readLine()) != null) sb.append(line);
                    br.close();

                    String json = sb.toString();
                    String tag = extractJsonField(json, "tag_name");
                    String htmlUrl = extractJsonField(json, "html_url");
                    if (htmlUrl.isEmpty()) htmlUrl = webBase + "/worick-b/Audio-Player/releases";

                    String installedVer = currentVersion;
                    try {
                        String pkgVer = getPackageManager().getPackageInfo(getPackageName(), 0).versionName;
                        if (pkgVer != null && !pkgVer.isEmpty()) installedVer = pkgVer;
                    } catch (Exception ignored) {}
                    String cleanRemote = tag.replaceFirst("^[vV]", "").trim();
                    String cleanLocal = installedVer.replaceFirst("^[vV]", "").trim();
                    boolean isNewer = !cleanRemote.isEmpty() && !cleanRemote.equals(cleanLocal);

                    final String fTag = tag;
                    final String fUrl = htmlUrl;
                    if (glView != null) {
                        glView.queueEvent(() -> nativeUpdateResult(fTag, fUrl, isNewer, false));
                        glView.requestRender();
                    }
                } else if (glView != null) {
                    glView.queueEvent(() -> nativeUpdateResult("", "", false, true));
                    glView.requestRender();
                }
            } catch (Exception e) {
                if (glView != null) {
                    glView.queueEvent(() -> nativeUpdateResult("", "", false, true));
                    glView.requestRender();
                }
            } finally {
                if (conn != null) conn.disconnect();
            }
        }).start();
    }

    private static String extractJsonField(String json, String key) {
        String pat = "\"" + key + "\"";
        int idx = json.indexOf(pat);
        if (idx < 0) return "";
        int colon = json.indexOf(':', idx + pat.length());
        int q1 = json.indexOf('"', colon + 1);
        int q2 = json.indexOf('"', q1 + 1);
        return (q1 >= 0 && q2 > q1) ? json.substring(q1 + 1, q2) : "";
    }

    private class KtuiGLSurfaceView extends GLSurfaceView implements GLSurfaceView.Renderer {
        private final Runnable redrawRunnable = this::requestRender;

        public KtuiGLSurfaceView(Context context) {
            super(context);
            setEGLContextClientVersion(3);
            setEGLConfigChooser(8, 8, 8, 8, 16, 8);
            setPreserveEGLContextOnPause(true);
            setRenderer(this);
            setRenderMode(RENDERMODE_WHEN_DIRTY);
        }

        public void cancelPendingRedraw() { removeCallbacks(redrawRunnable); }

        @Override
        public void onSurfaceCreated(GL10 gl, EGLConfig config) {
            String cfgPath = getFilesDir().getAbsolutePath() + "/player_config.cfg";
            nativeInit(getResources().getDisplayMetrics().density, cfgPath);
        }

        @Override
        public void onSurfaceChanged(GL10 gl, int width, int height) {
            nativeResize(width, height, topInsetPx, bottomInsetPx);
        }

        @Override
        public void onDrawFrame(GL10 gl) {
            removeCallbacks(redrawRunnable);
            int nextDelayMs = nativeRender();
            if (nextDelayMs < 0) {
                requestRender();
            } else if (nextDelayMs > 0) {
                postDelayed(redrawRunnable, nextDelayMs);
            }
        }

        @Override
        public boolean onTouchEvent(MotionEvent event) {
            final int x = (int) event.getX();
            final int y = (int) event.getY();
            final int action;
            switch (event.getActionMasked()) {
                case MotionEvent.ACTION_DOWN: action = TOUCH_DOWN; break;
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_CANCEL: action = TOUCH_UP; break;
                case MotionEvent.ACTION_MOVE: action = TOUCH_MOVE; break;
                default: action = -1; break;
            }
            if (action >= 0) {
                queueEvent(() -> nativeTouch(action, x, y));
                requestRender();
            }
            return true;
        }
    }
}
