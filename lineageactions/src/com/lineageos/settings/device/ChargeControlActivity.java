/* SPDX-License-Identifier: Apache-2.0 */
package com.lineageos.settings.device;

import android.os.Bundle;
import android.preference.PreferenceActivity;
import android.view.MenuItem;
import android.widget.Toast;

import androidx.preference.ListPreference;
import androidx.preference.PreferenceFragment;
import androidx.preference.PreferenceScreen;

import java.text.NumberFormat;

public final class ChargeControlActivity extends PreferenceActivity {
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        if (getActionBar() != null) getActionBar().setDisplayHomeAsUpEnabled(true);
        if (savedInstanceState == null) {
            getFragmentManager().beginTransaction()
                    .replace(android.R.id.content, new Controls()).commit();
        }
    }

    @Override
    public boolean onOptionsItemSelected(MenuItem item) {
        if (item.getItemId() == android.R.id.home) {
            finish();
            return true;
        }
        return super.onOptionsItemSelected(item);
    }

    public static final class Controls extends PreferenceFragment {
        private ListPreference mMode;
        private ListPreference mLimit;

        @Override
        public void onCreatePreferences(Bundle savedState, String rootKey) {
            PreferenceScreen screen = getPreferenceManager().createPreferenceScreen(getActivity());
            setPreferenceScreen(screen);

            mMode = new ListPreference(getActivity());
            mMode.setTitle(R.string.quark_charge_mode_title);
            mMode.setEntries(new CharSequence[] {
                getText(R.string.quark_charge_normal), getText(R.string.quark_charge_fast)
            });
            mMode.setEntryValues(new CharSequence[] { "normal", "fast" });
            addControl(screen, mMode, ChargeControlSettings.MODE);

            mLimit = new ListPreference(getActivity());
            mLimit.setTitle(R.string.quark_charge_limit_title);
            final int min = ChargeControlSettings.MIN_LIMIT;
            final int max = ChargeControlSettings.MAX_LIMIT;
            CharSequence[] labels = new CharSequence[max - min + 2];
            CharSequence[] values = new CharSequence[labels.length];
            labels[0] = getText(R.string.quark_charge_limit_off);
            values[0] = "0";
            NumberFormat percent = NumberFormat.getPercentInstance();
            for (int limit = min; limit <= max; limit++) {
                int index = limit - min + 1;
                labels[index] = percent.format(limit / 100.0);
                values[index] = Integer.toString(limit);
            }
            mLimit.setEntries(labels);
            mLimit.setEntryValues(values);
            addControl(screen, mLimit, ChargeControlSettings.LIMIT);
        }

        private void addControl(PreferenceScreen screen, ListPreference control, String key) {
            control.setKey(key);
            control.setPersistent(false);
            control.setDialogTitle(control.getTitle());
            control.setSummaryProvider(preference -> summary((ListPreference) preference));
            control.setOnPreferenceChangeListener((preference, newValue) -> {
                if (!ChargeControlSettings.set(getActivity(), key, (String) newValue)) {
                    Toast.makeText(getActivity(), R.string.quark_charge_save_error,
                            Toast.LENGTH_LONG).show();
                }
                refresh(control);
                return false;
            });
            screen.addPreference(control);
        }

        @Override
        public void onResume() {
            super.onResume();
            refresh(mMode);
            refresh(mLimit);
        }

        private void refresh(ListPreference entry) {
            String value = ChargeControlSettings.read(entry.getKey());
            boolean owner = ChargeControlSettings.isOwner(getActivity());
            entry.setEnabled(value != null && owner);
            entry.setValue(value);
        }

        private CharSequence summary(ListPreference entry) {
            String value = entry.getValue();
            if (value == null) return getText(R.string.quark_charge_unavailable);
            if (!ChargeControlSettings.isOwner(getActivity())) {
                return getString(R.string.quark_charge_owner, entry.getEntry());
            }
            if (entry == mMode) {
                return getString(R.string.quark_charge_mode_summary, entry.getEntry());
            }
            if ("0".equals(value)) return entry.getEntry();
            return getString(R.string.quark_charge_limit_summary, entry.getEntry());
        }
    }
}
