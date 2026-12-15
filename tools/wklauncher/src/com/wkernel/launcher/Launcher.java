package com.wkernel.launcher;

import android.app.Activity;
import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.graphics.Color;
import android.graphics.drawable.Drawable;
import android.os.Bundle;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.BaseAdapter;
import android.widget.GridView;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.List;

/**
 * Minimal home screen for wkernel mode 2: a grid of every launchable app the system
 * process knows about; tapping one asks the system to start it (in its own process).
 */
public class Launcher extends Activity {
    private static final class App {
        CharSequence label;
        Drawable icon;
        ComponentName component;
    }

    private final List<App> apps = new ArrayList<App>();

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        loadApps();

        GridView grid = new GridView(this);
        grid.setNumColumns(4);
        grid.setVerticalSpacing(dp(16));
        grid.setPadding(dp(8), dp(32), dp(8), dp(8));
        grid.setBackgroundColor(Color.rgb(0x1f, 0x3a, 0x5f));
        grid.setAdapter(new BaseAdapter() {
            @Override public int getCount() { return apps.size(); }
            @Override public Object getItem(int i) { return apps.get(i); }
            @Override public long getItemId(int i) { return i; }
            @Override public View getView(int i, View convert, ViewGroup parent) {
                return cell(apps.get(i));
            }
        });
        grid.setOnItemClickListener((parent, view, position, id) -> launch(apps.get(position)));
        setContentView(grid);
        autostart(grid);
    }

    /**
     * Test hook: if /data/local/tmp/wklauncher.autostart names a package, tap it once the
     * home screen is up (headless runs have no pointer to tap with).
     */
    private void autostart(View v) {
        java.io.File f = new java.io.File("/data/local/tmp/wklauncher.autostart");
        if (!f.isFile()) {
            return;
        }
        String pkg;
        try {
            java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(f));
            pkg = r.readLine();
            r.close();
        } catch (java.io.IOException e) {
            return;
        }
        if (pkg == null) {
            return;
        }
        final String want = pkg.trim();
        v.postDelayed(new Runnable() {
            @Override public void run() {
                for (App a : apps) {
                    if (a.component.getPackageName().equals(want)) {
                        launch(a);
                    }
                }
            }
        }, 1500);
    }

    private void loadApps() {
        PackageManager pm = getPackageManager();
        Intent main = new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER);
        for (ResolveInfo ri : pm.queryIntentActivities(main, 0)) {
            if (getPackageName().equals(ri.activityInfo.packageName)) {
                continue;
            }
            App a = new App();
            a.component = new ComponentName(ri.activityInfo.packageName, ri.activityInfo.name);
            try {
                a.label = ri.loadLabel(pm);
            } catch (Throwable t) {
                a.label = ri.activityInfo.packageName;
            }
            try {
                a.icon = ri.loadIcon(pm);
            } catch (Throwable t) {
                a.icon = null;
            }
            apps.add(a);
        }
        Collections.sort(apps, new Comparator<App>() {
            @Override public int compare(App x, App y) {
                return x.label.toString().compareToIgnoreCase(y.label.toString());
            }
        });
        System.err.println("[launcher] " + apps.size() + " apps");
    }

    private View cell(App a) {
        LinearLayout col = new LinearLayout(this);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setGravity(Gravity.CENTER_HORIZONTAL);
        ImageView iv = new ImageView(this);
        if (a.icon != null) {
            iv.setImageDrawable(a.icon);
        }
        col.addView(iv, new LinearLayout.LayoutParams(dp(48), dp(48)));
        TextView tv = new TextView(this);
        tv.setText(a.label);
        tv.setTextColor(Color.WHITE);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        tv.setSingleLine(true);
        tv.setGravity(Gravity.CENTER_HORIZONTAL);
        col.addView(tv, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));
        return col;
    }

    private void launch(App a) {
        System.err.println("[launcher] start " + a.component.flattenToShortString());
        Intent i = new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER)
                .setComponent(a.component)
                .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_RESET_TASK_IF_NEEDED);
        startActivity(i);
    }

    private int dp(int v) {
        return (int) (v * getResources().getDisplayMetrics().density + 0.5f);
    }
}
