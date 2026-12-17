/* SPDX-License-Identifier: Apache-2.0 */
package com.lineageos.settings.device;

import android.app.Activity;
import android.app.AlertDialog;
import android.os.Bundle;
import android.os.CountDownTimer;
import android.os.RemoteException;
import android.os.SystemClock;
import android.os.UserHandle;
import android.view.MenuItem;
import android.widget.ArrayAdapter;
import android.widget.ListView;
import android.widget.Toast;

public final class DisplayResolutionActivity extends Activity {
    private static final int[] WIDTHS = {720, 1080, 1440};
    private ListView mResolutions;
    private AlertDialog mConfirmation;
    private CountDownTimer mTimer;

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        if (UserHandle.myUserId() != UserHandle.USER_SYSTEM) {
            finish();
            return;
        }
        if (getActionBar() != null) {
            getActionBar().setDisplayHomeAsUpEnabled(true);
        }
        mResolutions = new ListView(this);
        mResolutions.setAdapter(new ArrayAdapter<>(this, android.R.layout.simple_list_item_single_choice,
                new CharSequence[] { getText(R.string.quark_resolution_hd),
                        getText(R.string.quark_resolution_fhd),
                        getText(R.string.quark_resolution_qhd) }));
        mResolutions.setChoiceMode(ListView.CHOICE_MODE_SINGLE);
        mResolutions.setOnItemClickListener((parent, view, position, id) -> selectResolution(position));
        setContentView(mResolutions);
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (isFinishing()) {
            return;
        }
        refreshSelection();
        if (DisplayResolutionController.deadline(this) != 0) {
            showConfirmation();
        }
    }

    private void selectResolution(int position) {
        if (DisplayResolutionController.deadline(this) != 0) {
            return;
        }
        int width = WIDTHS[position];
        try {
            if (DisplayResolutionController.currentProfileWidth() == width) {
                return;
            }
        } catch (RemoteException | RuntimeException e) {
            showError();
            return;
        }
        if (DisplayResolutionController.preview(this, width)) {
            // Build the confirmation window with the new display metrics.
            recreate();
        } else {
            refreshSelection();
            showError();
        }
    }

    private void refreshSelection() {
        try {
            int width = DisplayResolutionController.currentProfileWidth();
            mResolutions.clearChoices();
            for (int i = 0; i < WIDTHS.length; i++) {
                if (width == WIDTHS[i]) {
                    mResolutions.setItemChecked(i, true);
                    break;
                }
            }
            mResolutions.invalidateViews();
        } catch (RemoteException | RuntimeException e) {
            showError();
        }
    }

    private void showConfirmation() {
        dismissConfirmation();
        long remaining = DisplayResolutionController.deadline(this)
                - SystemClock.elapsedRealtime();
        if (remaining <= 0) {
            revert();
            return;
        }
        mConfirmation = new AlertDialog.Builder(this)
                .setTitle(R.string.quark_resolution_confirm_title)
                .setMessage(countdownMessage(remaining))
                .setPositiveButton(R.string.quark_resolution_keep, (dialog, which) -> {
                    if (!DisplayResolutionController.confirm(this)) {
                        revert();
                        return;
                    }
                    dismissConfirmation();
                    refreshSelection();
                })
                .setNegativeButton(R.string.quark_resolution_revert, (dialog, which) -> revert())
                .setOnCancelListener(dialog -> revert())
                .show();
        mTimer = new CountDownTimer(remaining, 1_000) {
            @Override
            public void onTick(long millisUntilFinished) {
                if (DisplayResolutionController.deadline(DisplayResolutionActivity.this) == 0) {
                    dismissConfirmation();
                    refreshSelection();
                } else {
                    mConfirmation.setMessage(countdownMessage(millisUntilFinished));
                }
            }

            @Override
            public void onFinish() {
                revert();
            }
        }.start();
    }

    private String countdownMessage(long remaining) {
        int seconds = (int) ((remaining + 999) / 1_000);
        return getResources().getQuantityString(R.plurals.quark_resolution_countdown,
                seconds, seconds);
    }

    private void revert() {
        dismissConfirmation();
        if (!DisplayResolutionController.rollback(this)) {
            showError();
        }
        refreshSelection();
    }

    private void dismissConfirmation() {
        if (mTimer != null) {
            mTimer.cancel();
            mTimer = null;
        }
        if (mConfirmation != null) {
            mConfirmation.dismiss();
            mConfirmation = null;
        }
    }

    private void showError() {
        Toast.makeText(this, R.string.quark_resolution_error, Toast.LENGTH_LONG).show();
    }

    @Override
    protected void onStop() {
        dismissConfirmation();
        super.onStop();
    }

    @Override
    public boolean onOptionsItemSelected(MenuItem item) {
        if (item.getItemId() == android.R.id.home) {
            finish();
            return true;
        }
        return super.onOptionsItemSelected(item);
    }
}
