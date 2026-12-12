package com.worickb.audioplayer;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Intent;
import android.media.AudioAttributes;
import android.media.AudioFocusRequest;
import android.media.AudioManager;
import android.media.MediaMetadata;
import android.media.session.MediaSession;
import android.media.session.PlaybackState;
import android.os.Build;
import android.os.IBinder;

public class PlaybackService extends Service {
    public static final String CHANNEL_ID = "worickb_player_channel";
    public static final int NOTIF_ID = 1001;

    public static final String ACTION_PREV   = "com.worickb.audioplayer.PREV";
    public static final String ACTION_PLAY   = "com.worickb.audioplayer.PLAY";
    public static final String ACTION_NEXT   = "com.worickb.audioplayer.NEXT";
    public static final String ACTION_REPEAT = "com.worickb.audioplayer.REPEAT";
    public static final String ACTION_STOP   = "com.worickb.audioplayer.STOP";

    private static PlaybackService instance;
    private MediaSession mediaSession;
    private AudioManager audioManager;
    private AudioFocusRequest focusRequest;
    private boolean ignoreAudioFocus = true;
    private boolean currentlyPlaying = false;

    public static PlaybackService getInstance() {
        return instance;
    }

    @Override
    public void onCreate() {
        super.onCreate();
        instance = this;
        createNotificationChannel();
        audioManager = (AudioManager) getSystemService(AUDIO_SERVICE);

        mediaSession = new MediaSession(this, "WorickBAudioSession");
        mediaSession.setCallback(new MediaSession.Callback() {
            @Override
            public void onPlay() { nativeMediaCommand(0); }
            @Override
            public void onPause() { nativeMediaCommand(0); }
            @Override
            public void onSkipToNext() { nativeMediaCommand(1); }
            @Override
            public void onSkipToPrevious() { nativeMediaCommand(2); }
            @Override
            public void onSeekTo(long posMs) { nativeMediaSeek(posMs / 1000.0); }
            @Override
            public void onCustomAction(String action, android.os.Bundle extras) {
                if (ACTION_REPEAT.equals(action)) nativeMediaCommand(5);
                else if (ACTION_STOP.equals(action)) {
                    currentlyPlaying = false;
                    nativeMediaCommand(3);
                    abandonFocus();
                    stopForeground(true);
                    stopSelf();
                }
            }
            @Override
            public void onStop() {
                currentlyPlaying = false;
                nativeMediaCommand(3);
                abandonFocus();
                stopForeground(true);
                stopSelf();
            }
        });
        mediaSession.setActive(true);
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        if (intent != null && intent.getAction() != null) {
            String act = intent.getAction();
            if (ACTION_PLAY.equals(act)) nativeMediaCommand(0);
            else if (ACTION_NEXT.equals(act)) nativeMediaCommand(1);
            else if (ACTION_PREV.equals(act)) nativeMediaCommand(2);
            else if (ACTION_REPEAT.equals(act)) nativeMediaCommand(5);
            else if (ACTION_STOP.equals(act)) {
                currentlyPlaying = false;
                nativeMediaCommand(3);
                abandonFocus();
                stopForeground(true);
                stopSelf();
                return START_NOT_STICKY;
            }
        }
        return START_STICKY;
    }

    @Override
    public void onDestroy() {
        instance = null;
        if (mediaSession != null) {
            mediaSession.setActive(false);
            mediaSession.release();
        }
        abandonFocus();
        super.onDestroy();
    }

    @Override
    public void onTaskRemoved(Intent rootIntent) {
        super.onTaskRemoved(rootIntent);
    }

    public void setIgnoreAudioFocus(boolean ignore) {
        this.ignoreAudioFocus = ignore;
        if (ignore) abandonFocus();
    }

    private void syncFocus(boolean isPlaying) {
        if (audioManager == null) return;
        if (ignoreAudioFocus || !isPlaying) {
            abandonFocus();
            return;
        }
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            if (focusRequest == null) {
                focusRequest = new AudioFocusRequest.Builder(AudioManager.AUDIOFOCUS_GAIN)
                    .setAudioAttributes(new AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_MEDIA)
                        .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                        .build())
                    .setOnAudioFocusChangeListener(change -> {
                        if (!ignoreAudioFocus && (change == AudioManager.AUDIOFOCUS_LOSS || change == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT)) {
                            nativeMediaCommand(4);
                        }
                    })
                    .build();
            }
            audioManager.requestAudioFocus(focusRequest);
        }
    }

    private void abandonFocus() {
        if (audioManager != null && Build.VERSION.SDK_INT >= Build.VERSION_CODES.O && focusRequest != null) {
            audioManager.abandonAudioFocusRequest(focusRequest);
        }
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    public void updateNotification(String title, String artist, boolean isPlaying, long posMs, long durMs, float speed, int repeatMode) {
        this.currentlyPlaying = isPlaying;
        syncFocus(isPlaying);

        String repeatLabel = (repeatMode == 0) ? "Rep: Off"
                           : (repeatMode == 1) ? "Rep: Pasta" : "Rep: 1 Faixa";
        android.graphics.drawable.Icon repeatIcon = buildRepeatIcon(repeatMode);

        MediaMetadata.Builder meta = new MediaMetadata.Builder()
            .putString(MediaMetadata.METADATA_KEY_TITLE, title)
            .putString(MediaMetadata.METADATA_KEY_ARTIST, artist)
            .putLong(MediaMetadata.METADATA_KEY_DURATION, Math.max(0L, durMs));
        mediaSession.setMetadata(meta.build());

        int stateCode = isPlaying ? PlaybackState.STATE_PLAYING : PlaybackState.STATE_PAUSED;
        long actions = PlaybackState.ACTION_PLAY | PlaybackState.ACTION_PAUSE | PlaybackState.ACTION_PLAY_PAUSE |
                       PlaybackState.ACTION_SKIP_TO_NEXT | PlaybackState.ACTION_SKIP_TO_PREVIOUS |
                       PlaybackState.ACTION_SEEK_TO | PlaybackState.ACTION_STOP;
        PlaybackState pbState = new PlaybackState.Builder()
            .setActions(actions)
            .addCustomAction(new PlaybackState.CustomAction.Builder(ACTION_REPEAT, repeatLabel, android.R.drawable.ic_menu_rotate).build())
            .addCustomAction(new PlaybackState.CustomAction.Builder(ACTION_STOP, "Fechar", android.R.drawable.ic_menu_close_clear_cancel).build())
            .setState(stateCode, Math.max(0L, posMs), isPlaying ? speed : 0.0f)
            .build();
        mediaSession.setPlaybackState(pbState);

        Intent openIntent = new Intent(this, MainActivity.class);
        PendingIntent contentPi = PendingIntent.getActivity(this, 0, openIntent, PendingIntent.FLAG_IMMUTABLE);

        PendingIntent prevPi = buildActionPi(ACTION_PREV, 1);
        PendingIntent playPi = buildActionPi(ACTION_PLAY, 2);
        PendingIntent nextPi = buildActionPi(ACTION_NEXT, 3);
        PendingIntent repeatPi = buildActionPi(ACTION_REPEAT, 4);
        PendingIntent stopPi = buildActionPi(ACTION_STOP, 5);

        int playIcon = isPlaying ? android.R.drawable.ic_media_pause : android.R.drawable.ic_media_play;
        String playLabel = isPlaying ? "Pausar" : "Tocar";

        Notification.Builder nb = (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O)
            ? new Notification.Builder(this, CHANNEL_ID)
            : new Notification.Builder(this);

        nb.setSmallIcon(android.R.drawable.ic_media_play)
          .setContentTitle(title)
          .setContentText(artist)
          .setContentIntent(contentPi)
          .setColor(0xFF941226)
          .setColorized(true)
          .setOngoing(isPlaying)
          .setVisibility(Notification.VISIBILITY_PUBLIC)
          .addAction(new Notification.Action.Builder(android.R.drawable.ic_media_previous, "Anterior", prevPi).build())
          .addAction(new Notification.Action.Builder(playIcon, playLabel, playPi).build())
          .addAction(new Notification.Action.Builder(android.R.drawable.ic_media_next, "Próxima", nextPi).build())
          .addAction(new Notification.Action.Builder(repeatIcon, repeatLabel, repeatPi).build())
          .addAction(new Notification.Action.Builder(android.R.drawable.ic_menu_close_clear_cancel, "Fechar", stopPi).build())
          .setStyle(new Notification.MediaStyle()
              .setMediaSession(mediaSession.getSessionToken())
              .setShowActionsInCompactView(0, 1, 2));

        startForeground(NOTIF_ID, nb.build());
    }

    private PendingIntent buildActionPi(String action, int reqCode) {
        Intent i = new Intent(this, PlaybackService.class);
        i.setAction(action);
        return PendingIntent.getService(this, reqCode, i, PendingIntent.FLAG_IMMUTABLE);
    }

    private android.graphics.drawable.Icon buildRepeatIcon(int mode) {
        int s = 96;
        android.graphics.Bitmap bmp = android.graphics.Bitmap.createBitmap(s, s, android.graphics.Bitmap.Config.ARGB_8888);
        android.graphics.Canvas c = new android.graphics.Canvas(bmp);
        android.graphics.Paint p = new android.graphics.Paint(android.graphics.Paint.ANTI_ALIAS_FLAG);
        p.setColor(0xFFFFFFFF);
        p.setStyle(android.graphics.Paint.Style.STROKE);
        p.setStrokeWidth(7.5f);
        p.setStrokeCap(android.graphics.Paint.Cap.ROUND);
        p.setStrokeJoin(android.graphics.Paint.Join.ROUND);

        android.graphics.RectF oval = new android.graphics.RectF(18f, 20f, 78f, 76f);
        c.drawArc(oval, 200f, 140f, false, p);
        c.drawArc(oval, 20f, 140f, false, p);
        c.drawLine(75f, 36f, 79f, 22f, p);
        c.drawLine(75f, 36f, 61f, 34f, p);
        c.drawLine(21f, 60f, 17f, 74f, p);
        c.drawLine(21f, 60f, 35f, 62f, p);

        if (mode == 0) {
            c.drawLine(20f, 76f, 76f, 20f, p);
        } else if (mode == 2) {
            p.setStyle(android.graphics.Paint.Style.FILL);
            p.setTextAlign(android.graphics.Paint.Align.CENTER);
            p.setTextSize(34f);
            p.setFakeBoldText(true);
            c.drawText("1", s * 0.5f, 60f, p);
        }
        return android.graphics.drawable.Icon.createWithBitmap(bmp);
    }

    private void createNotificationChannel() {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            NotificationChannel ch = new NotificationChannel(CHANNEL_ID, "Reprodução de Áudio", NotificationManager.IMPORTANCE_LOW);
            ch.setShowBadge(false);
            NotificationManager nm = getSystemService(NotificationManager.class);
            if (nm != null) nm.createNotificationChannel(ch);
        }
    }

    private static native void nativeMediaCommand(int cmd);
    private static native void nativeMediaSeek(double targetSec);
}
