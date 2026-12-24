package android.app;

import android.content.ComponentName;

/** Of the hidden class only what x86dbt.Windows overrides. */
public abstract class TaskStackListener {
    public void onTaskCreated(int taskId, ComponentName name) {}
    public void onTaskRemoved(int taskId) {}
    public void onTaskMovedToFront(ActivityManager.RunningTaskInfo info) {}
    public void onTaskMovedToBack(ActivityManager.RunningTaskInfo info) {}
    public void onActivityRequestedOrientationChanged(int taskId, int requestedOrientation) {}
}
