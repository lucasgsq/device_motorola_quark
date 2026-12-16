/* SPDX-License-Identifier: Apache-2.0 */
package com.lineageos.settings.device;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;

public final class ChargeControlBootReceiver extends BroadcastReceiver {
    @Override
    public void onReceive(Context context, Intent intent) {
        final PendingResult result = goAsync();
        final Context app = context.getApplicationContext();
        new Thread(() -> {
            try {
                ChargeControlSettings.restore(app);
            } finally {
                result.finish();
            }
        }, "QuarkChargeControl").start();
    }
}
