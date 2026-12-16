/* SPDX-License-Identifier: Apache-2.0 */
package com.lineageos.settings.device;

import android.content.Context;
import android.content.SharedPreferences;
import android.os.UserManager;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileDescriptor;
import java.io.FileReader;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

final class ChargeControlSettings {
    static final String LIMIT = "charge_limit";
    static final String MODE = "usb_charge_mode";
    static final int MIN_LIMIT = 50;
    static final int MAX_LIMIT = 99;

    private static final String TAG = "QuarkChargeControl";
    private static final File DEVICE =
            new File("/sys/devices/f9925000.i2c/i2c-0/0-001c");

    private ChargeControlSettings() {}

    static boolean isOwner(Context context) {
        UserManager users = context.getSystemService(UserManager.class);
        return users != null && users.isSystemUser();
    }

    private static SharedPreferences preferences(Context context) {
        return context.createDeviceProtectedStorageContext()
                .getSharedPreferences("charge_control", Context.MODE_PRIVATE);
    }

    static String read(String key) {
        try (BufferedReader in = new BufferedReader(new FileReader(new File(DEVICE, key)))) {
            String value = in.readLine();
            return isValid(key, value) ? value : null;
        } catch (IOException e) {
            return null;
        }
    }

    private static boolean isValid(String key, String value) {
        if (MODE.equals(key)) {
            return "normal".equals(value) || "fast".equals(value);
        }
        if (!LIMIT.equals(key) || value == null) return false;
        try {
            int limit = Integer.parseInt(value);
            return limit == 0 || (limit >= MIN_LIMIT && limit <= MAX_LIMIT);
        } catch (NumberFormatException e) {
            return false;
        }
    }

    private static boolean apply(String key, String value) {
        if (!isValid(key, value)) return false;
        if (value.equals(read(key))) return true;
        byte[] bytes = (value + "\n").getBytes(StandardCharsets.US_ASCII);
        try {
            FileDescriptor fd = Os.open(new File(DEVICE, key).getPath(),
                    OsConstants.O_WRONLY | OsConstants.O_CLOEXEC, 0);
            try {
                if (Os.write(fd, bytes, 0, bytes.length) != bytes.length) return false;
            } finally {
                Os.close(fd);
            }
            return value.equals(read(key));
        } catch (ErrnoException | IOException e) {
            Log.w(TAG, "Could not apply " + key, e);
            return false;
        }
    }

    static synchronized boolean set(Context context, String key, String value) {
        if (!isOwner(context)) return false;
        String previous = read(key);
        if (previous == null || !apply(key, value)) return false;
        SharedPreferences prefs = preferences(context);
        String saved = prefs.getString(key, null);
        if (prefs.edit().putString(key, value).commit()) return true;
        if (saved == null) {
            prefs.edit().remove(key).commit();
        } else {
            prefs.edit().putString(key, saved).commit();
        }
        apply(key, previous);
        return false;
    }

    static synchronized void restore(Context context) {
        if (!isOwner(context)) return;
        SharedPreferences prefs = preferences(context);
        for (String key : new String[] { MODE, LIMIT }) {
            String value = prefs.getString(key, null);
            if (value != null && !apply(key, value)) {
                Log.w(TAG, "Saved choice could not be restored for " + key);
            }
        }
    }
}
