package com.xre.betterpassthrough;

import android.app.Activity;
import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Switch;
import android.widget.TextView;

import java.io.BufferedReader;
import java.io.InputStreamReader;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** One page: the three modes, night vision, brightness. Everything goes through the module's ctl.sh, as root. */
public class MainActivity extends Activity {
    private static final String CTL = "/data/adb/modules/xre_better_passthrough/ctl.sh";
    private static final int BG = 0xFF0B1117, CARD = 0xFF16202A, ON = 0xFF12403B, ACCENT = 0xFF5EEAD4, TEXT = 0xFFE8EEF2, DIM = 0xFF93A4B1, WARN = 0xFFFBBF24;

    private final ExecutorService io = Executors.newSingleThreadExecutor();
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final LinearLayout[] cards = new LinearLayout[3];
    private final TextView[] titles = new TextView[3];
    private TextView status, live, gainText;
    private Switch night;
    private SeekBar gain;
    private LinearLayout controls;
    private boolean filling, resumed;
    private final Runnable poll = new Runnable() {
        @Override public void run() { ctl("status"); } // show() asks for the next one, only while root answers: no string of Magisk prompts
    };

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        getWindow().setStatusBarColor(BG);
        getWindow().setNavigationBarColor(BG);
        LinearLayout page = column();
        page.setPadding(dp(28), dp(24), dp(28), dp(28));
        page.addView(text(getString(R.string.app), 28, TEXT, true));
        status = text(getString(R.string.working), 15, DIM, false);
        status.setPadding(0, dp(4), 0, dp(16));
        status.setOnClickListener(v -> ctl("status"));
        page.addView(status);

        controls = column();
        int[] t = {R.string.m0, R.string.m1, R.string.m2}, d = {R.string.d0, R.string.d1, R.string.d2};
        for (int i = 0; i < 3; i++) {
            final int mode = i;
            LinearLayout c = cards[i] = column();
            c.setPadding(dp(20), dp(16), dp(20), dp(16));
            titles[i] = text(getString(t[i]), 20, TEXT, true);
            c.addView(titles[i]);
            c.addView(text(getString(d[i]), 15, DIM, false));
            c.setOnClickListener(v -> { select(mode); ctl("mode " + mode); });
            controls.addView(c, gap());
        }
        LinearLayout n = column();
        n.setPadding(dp(20), dp(12), dp(20), dp(16));
        n.setBackground(shape(CARD, 0));
        night = new Switch(this);
        night.setText(R.string.night);
        night.setTextSize(20);
        night.setTextColor(TEXT);
        night.setTypeface(Typeface.DEFAULT_BOLD);
        night.setMinHeight(dp(48));
        night.setThumbTintList(ColorStateList.valueOf(ACCENT));
        night.setOnCheckedChangeListener((v, on) -> { if (!filling) ctl("night " + (on ? 1 : 0)); });
        n.addView(night);
        n.addView(text(getString(R.string.nightd), 15, DIM, false));
        gainText = text("", 16, TEXT, false);
        gainText.setPadding(0, dp(16), 0, dp(4));
        n.addView(gainText);
        gain = new SeekBar(this);
        gain.setMax(25); // 50 to 300 %, by 10
        gain.setMinimumHeight(dp(44));
        gain.setProgressTintList(ColorStateList.valueOf(ACCENT));
        gain.setThumbTintList(ColorStateList.valueOf(ACCENT));
        gain.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar s, int p, boolean user) { gainText.setText(getString(R.string.gain, 50 + p * 10)); }
            @Override public void onStartTrackingTouch(SeekBar s) { filling = true; }
            @Override public void onStopTrackingTouch(SeekBar s) { filling = false; ctl("gain " + (50 + s.getProgress() * 10)); }
        });
        n.addView(gain);
        controls.addView(n, gap());
        page.addView(controls);
        live = text("", 13, DIM, false);
        page.addView(live);

        ScrollView scroll = new ScrollView(this);
        scroll.setBackgroundColor(BG);
        scroll.setFillViewport(true);
        scroll.addView(page);
        setContentView(scroll);
        select(-1);
        enable(false);
    }

    @Override protected void onResume() { super.onResume(); resumed = true; ui.post(poll); }
    @Override protected void onPause() { super.onPause(); resumed = false; ui.removeCallbacks(poll); }
    @Override protected void onDestroy() { super.onDestroy(); io.shutdown(); }

    private void ctl(final String args) {
        if (io.isShutdown()) return;
        io.execute(() -> {
            final Map<String, String> r = new HashMap<>();
            boolean root = false;
            try {
                Process p = new ProcessBuilder("su", "-c", "echo root=1; [ -f " + CTL + " ] && sh " + CTL + " " + args).redirectErrorStream(true).start();
                p.getOutputStream().close();
                try (BufferedReader in = new BufferedReader(new InputStreamReader(p.getInputStream()))) {
                    for (String l; (l = in.readLine()) != null; ) {
                        int e = l.indexOf('=');
                        if (e > 0) r.put(l.substring(0, e), l.substring(e + 1));
                    }
                }
                p.waitFor();
                root = "1".equals(r.get("root"));
            } catch (Exception ignored) {
                // no su, or refused: shown below
            }
            final boolean ok = root;
            ui.post(() -> show(ok, r));
        });
    }

    private void show(boolean root, Map<String, String> r) {
        String state = r.get("state");
        int msg = !root ? R.string.noroot : state == null ? R.string.nomodule : state.equals("active") ? R.string.ok
                : state.equals("incompatible") ? R.string.incompat : state.equals("safety") ? R.string.safety : R.string.reboot;
        boolean good = msg == R.string.ok;
        status.setText(msg);
        status.setTextColor(good ? ACCENT : WARN);
        enable(good);
        ui.removeCallbacks(poll);
        if (root && resumed) ui.postDelayed(poll, 3000);
        if (!good || filling) return;
        filling = true;
        select(num(r.get("mode"), 0));
        night.setChecked(num(r.get("night"), 0) == 1);
        gain.setProgress((num(r.get("gain"), 100) - 50) / 10);
        gainText.setText(getString(R.string.gain, 50 + gain.getProgress() * 10));
        filling = false;
        live.setText(r.containsKey("live") ? r.get("live") : "");
        if (num(r.get("laser_cuts"), 0) > 0 && night.isChecked()) {
            status.setText(R.string.cut);
            status.setTextColor(WARN);
        }
    }

    private void select(int mode) {
        for (int i = 0; i < 3; i++) {
            cards[i].setBackground(new RippleDrawable(ColorStateList.valueOf(0x405EEAD4), shape(i == mode ? ON : CARD, i == mode ? ACCENT : 0), null));
            titles[i].setTextColor(i == mode ? ACCENT : TEXT);
            cards[i].setSelected(i == mode);
        }
    }
    private void enable(boolean on) {
        controls.setAlpha(on ? 1f : 0.4f);
        for (View c : cards) c.setEnabled(on);
        night.setEnabled(on);
        gain.setEnabled(on);
    }

    private static int num(String s, int def) { try { return Integer.parseInt(s.trim()); } catch (Exception e) { return def; } }
    private int dp(int v) { return Math.round(v * getResources().getDisplayMetrics().density); }
    private LinearLayout column() { LinearLayout l = new LinearLayout(this); l.setOrientation(LinearLayout.VERTICAL); return l; }
    private LinearLayout.LayoutParams gap() {
        LinearLayout.LayoutParams p = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        p.bottomMargin = dp(12);
        return p;
    }
    private GradientDrawable shape(int fill, int line) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(fill);
        g.setCornerRadius(dp(16));
        g.setStroke(dp(2), line == 0 ? Color.TRANSPARENT : line);
        return g;
    }
    private TextView text(String s, int sp, int colour, boolean bold) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(sp);
        t.setTextColor(colour);
        t.setGravity(Gravity.START);
        if (bold) t.setTypeface(Typeface.DEFAULT_BOLD);
        return t;
    }
}
