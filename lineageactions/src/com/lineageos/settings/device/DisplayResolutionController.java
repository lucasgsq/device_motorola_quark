/* SPDX-License-Identifier: Apache-2.0 */
package com.lineageos.settings.device;

import android.graphics.Point;
import android.os.RemoteException;
import android.os.UserHandle;
import android.util.Log;
import android.view.Display;
import android.view.IWindowManager;
import android.view.WindowManagerGlobal;

final class DisplayResolutionController {
    private static final String TAG = "QuarkDisplayResolution";
    private static final int DISPLAY = Display.DEFAULT_DISPLAY;
    private static final int USER = UserHandle.USER_SYSTEM;

    private DisplayResolutionController() {}

    static int currentProfileWidth() throws RemoteException {
        Point size = new Point();
        WindowManagerGlobal.getWindowManagerService().getBaseDisplaySize(DISPLAY, size);
        return size.y == size.x * 16 / 9 ? size.x : 0;
    }

    static boolean setResolution(int width) {
        if (width != 720 && width != 1080 && width != 1440) {
            return false;
        }
        IWindowManager wm = WindowManagerGlobal.getWindowManagerService();
        Point previous = new Point();
        try {
            wm.getBaseDisplaySize(DISPLAY, previous);
            int density = wm.getBaseDisplayDensity(DISPLAY);
            if (previous.x <= 0 || previous.y <= 0 || density <= 0) {
                return false;
            }

            int height = width * 16 / 9;
            if (previous.x == width && previous.y == height) {
                return true;
            }
            int newDensity = Math.round(density * (float) width / previous.x);
            try {
                apply(wm, width, height, newDensity);
                return true;
            } catch (RemoteException | RuntimeException e) {
                // Restore the old size and density if only part of the change took effect.
                try {
                    apply(wm, previous.x, previous.y, density);
                } catch (RemoteException | RuntimeException restoreError) {
                    e.addSuppressed(restoreError);
                }
                throw e;
            }
        } catch (RemoteException | RuntimeException e) {
            Log.e(TAG, "Could not set display resolution", e);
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
}
