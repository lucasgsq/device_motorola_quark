/* Copyright 2026 The LineageOS Project. SPDX-License-Identifier: Apache-2.0 */
package com.lineageos.settings.device;

import android.system.ErrnoException;
import android.system.Os;
import android.util.AtomicFile;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;

/** Device-wide preference; shared preferences are unavailable in charger mode. */
public final class UsbAutoBootSettings {
    private static final String TAG = "QuarkUsbAutoBoot";
    static final int MIN_CAPACITY = 5;
    static final int MAX_CAPACITY = 100;
    private static final File DIRECTORY = new File("/persist/quark_usb_boot");
    private static final AtomicFile ENABLED = new AtomicFile(new File(DIRECTORY, "enabled"));
    private static final AtomicFile CAPACITY = new AtomicFile(new File(DIRECTORY, "min_capacity"));

    private UsbAutoBootSettings() {}

    private static boolean readFlag() throws IOException {
        try (FileInputStream in = ENABLED.openRead()) {
            int value = in.read();
            if ((value != '0' && value != '1') || in.read() != '\n' || in.read() != -1) {
                throw new IOException("Invalid USB boot preference");
            }
            return value == '1';
        }
    }

    public static synchronized boolean isEnabled() {
        try {
            return readFlag();
        } catch (IOException e) {
            return false;
        }
    }

    public static synchronized boolean setEnabled(boolean enabled) {
        if (!write(ENABLED, enabled ? "1" : "0")) return false;
        try {
            return readFlag() == enabled;
        } catch (IOException e) {
            return false;
        }
    }

    static synchronized int getMinimumCapacity() {
        try (FileInputStream in = CAPACITY.openRead()) {
            int value = 0;
            int count = 0;
            int digit;
            while ((digit = in.read()) >= '0' && digit <= '9' && count < 3) {
                value = value * 10 + digit - '0';
                count++;
            }
            if (digit == '\n' && in.read() == -1 && isValidCapacity(value)) return value;
        } catch (IOException e) {
            // Missing preference on older builds uses the existing minimum.
        }
        return MIN_CAPACITY;
    }

    static synchronized boolean setMinimumCapacity(int capacity) {
        return isValidCapacity(capacity) && write(CAPACITY, Integer.toString(capacity))
                && getMinimumCapacity() == capacity;
    }

    private static boolean isValidCapacity(int capacity) {
        return capacity >= MIN_CAPACITY && capacity <= MAX_CAPACITY;
    }

    private static boolean write(AtomicFile config, String value) {
        FileOutputStream output = null;
        try {
            output = config.startWrite();
            Os.fchmod(output.getFD(), 0600);
            output.write((value + "\n").getBytes(StandardCharsets.US_ASCII));
            config.finishWrite(output);
            return true;
        } catch (IOException | ErrnoException e) {
            if (output != null) config.failWrite(output);
            Log.e(TAG, "Could not persist USB boot preference", e);
            return false;
        }
    }
}
