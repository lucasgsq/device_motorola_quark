/* SPDX-License-Identifier: Apache-2.0 */
package com.lineageos.settings.device;

import android.app.AlarmManager;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Point;
import android.os.RemoteException;
import android.os.SystemClock;
import android.os.UserHandle;
import android.util.Log;
import android.view.Display;
import android.view.IWindowManager;
import android.view.WindowManagerGlobal;

public final class DisplayResolutionController {
    private static final String TAG = "QuarkDisplayResolution";
    private static final String PREFS = "display_resolution_preview";
    private static final String DEADLINE = "deadline";
    private static final String WIDTH = "width";
    private static final String HEIGHT = "height";
    private static final String DENSITY = "density";
    private static final int DISPLAY = Display.DEFAULT_DISPLAY;
    private static final int USER = UserHandle.USER_SYSTEM;
    private static final long PREVIEW_MS = 15_000;
    private static final long RETRY_MS = 5_000;

    private DisplayResolutionController() {}

    private static SharedPreferences state(Context context) {
        return context.createDeviceProtectedStorageContext()
                .getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    static long deadline(Context context) {
        return state(context).getLong(DEADLINE, 0);
    }

    static int currentProfileWidth() throws RemoteException {
        Point size = new Point();
        WindowManagerGlobal.getWindowManagerService().getBaseDisplaySize(DISPLAY, size);
        return size.y == size.x * 16 / 9 ? size.x : 0;
    }

    static boolean preview(Context context, int width) {
        if ((width != 720 && width != 1080 && width != 1440) || deadline(context) != 0) {
            return false;
        }
        try {
            IWindowManager wm = WindowManagerGlobal.getWindowManagerService();
            Point previous = new Point();
            wm.getBaseDisplaySize(DISPLAY, previous);
            int density = wm.getBaseDisplayDensity(DISPLAY);
            if (previous.x <= 0 || previous.y <= 0 || density <= 0) {
                return false;
            }

            long deadline = SystemClock.elapsedRealtime() + PREVIEW_MS;
            // Record the rollback before changing either of the persistent overrides.
            if (!state(context).edit().putInt(WIDTH, previous.x).putInt(HEIGHT, previous.y)
                    .putInt(DENSITY, density).putLong(DEADLINE, deadline).commit()) {
                state(context).edit().clear().commit();
                return false;
            }
            scheduleRollback(context, deadline, deadline);
            apply(wm, width, width * 16 / 9, Math.round(density * (float) width / previous.x));
            return true;
        } catch (RemoteException | RuntimeException e) {
            Log.e(TAG, "Could not preview display resolution", e);
            rollback(context);
            return false;
        }
    }

    private static void apply(IWindowManager wm, int width, int height, int density)
            throws RemoteException {
        Point nativeSize = new Point();
        wm.getInitialDisplaySize(DISPLAY, nativeSize);
        if (width == nativeSize.x && height == nativeSize.y) {
            wm.clearForcedDisplaySize(DISPLAY);
        } else {
            wm.setForcedDisplaySize(DISPLAY, width, height);
        }
        if (density == wm.getInitialDisplayDensity(DISPLAY)) {
            wm.clearForcedDisplayDensityForUser(DISPLAY, USER);
        } else {
            wm.setForcedDisplayDensityForUser(DISPLAY, density, USER);
        }
        Point applied = new Point();
        wm.getBaseDisplaySize(DISPLAY, applied);
        if (applied.x != width || applied.y != height
                || wm.getBaseDisplayDensity(DISPLAY) != density) {
            throw new IllegalStateException("WindowManager did not apply the display profile");
        }
    }

    static boolean confirm(Context context) {
        long deadline = deadline(context);
        if (deadline == 0) {
            return false;
        }
        if (SystemClock.elapsedRealtime() >= deadline) {
            rollback(context);
            return false;
        }
        return finishPreview(context, deadline);
    }

    static boolean rollback(Context context) {
        SharedPreferences state = state(context);
        long deadline = state.getLong(DEADLINE, 0);
        if (deadline == 0) {
            return true;
        }
        try {
            apply(WindowManagerGlobal.getWindowManagerService(), state.getInt(WIDTH, 0),
                    state.getInt(HEIGHT, 0), state.getInt(DENSITY, 0));
            if (finishPreview(context, deadline)) {
                return true;
            }
        } catch (RemoteException | RuntimeException e) {
            Log.e(TAG, "Could not restore display resolution", e);
        }
        scheduleRollback(context, deadline, SystemClock.elapsedRealtime() + RETRY_MS);
        return false;
    }

    private static boolean finishPreview(Context context, long deadline) {
        SharedPreferences state = state(context);
        int width = state.getInt(WIDTH, 0);
        int height = state.getInt(HEIGHT, 0);
        int density = state.getInt(DENSITY, 0);
        if (!state.edit().clear().commit()) {
            state.edit().putInt(WIDTH, width).putInt(HEIGHT, height).putInt(DENSITY, density)
                    .putLong(DEADLINE, deadline).commit();
            return false;
        }
        AlarmManager alarm = context.getSystemService(AlarmManager.class);
        alarm.cancel(rollbackIntent(context, deadline));
        return true;
    }

    private static void scheduleRollback(Context context, long deadline, long at) {
        context.getSystemService(AlarmManager.class).setExactAndAllowWhileIdle(
                AlarmManager.ELAPSED_REALTIME_WAKEUP, at, rollbackIntent(context, deadline));
    }

    private static PendingIntent rollbackIntent(Context context, long deadline) {
        Intent intent = new Intent(context, RollbackReceiver.class).putExtra(DEADLINE, deadline);
        return PendingIntent.getBroadcast(context, 0, intent,
                PendingIntent.FLAG_IMMUTABLE | PendingIntent.FLAG_UPDATE_CURRENT);
    }

    public static final class RollbackReceiver extends BroadcastReceiver {
        @Override
        public void onReceive(Context context, Intent intent) {
            if (UserHandle.myUserId() == USER
                    && (Intent.ACTION_LOCKED_BOOT_COMPLETED.equals(intent.getAction())
                            || intent.getLongExtra(DEADLINE, -1) == deadline(context))) {
                rollback(context);
            }
        }
    }
}
