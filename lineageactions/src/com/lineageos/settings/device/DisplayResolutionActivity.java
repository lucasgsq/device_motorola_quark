/* SPDX-License-Identifier: Apache-2.0 */
package com.lineageos.settings.device;

import android.app.Activity;
import android.os.Bundle;
import android.os.RemoteException;
import android.os.UserHandle;
import android.view.MenuItem;
import android.widget.ArrayAdapter;
import android.widget.ListView;
import android.widget.Toast;

public final class DisplayResolutionActivity extends Activity {
    private static final int[] WIDTHS = {720, 1080, 1440};
    private ListView mResolutions;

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
    }

    private void selectResolution(int position) {
        if (!DisplayResolutionController.setResolution(WIDTHS[position])) {
            showError();
        }
        refreshSelection();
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

    private void showError() {
        Toast.makeText(this, R.string.quark_resolution_error, Toast.LENGTH_LONG).show();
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
