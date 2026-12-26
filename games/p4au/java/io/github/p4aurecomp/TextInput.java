package io.github.p4aurecomp;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.DialogInterface;
import android.text.InputFilter;
import android.text.InputType;
import android.view.Window;
import android.view.WindowManager;
import android.view.inputmethod.InputMethodManager;
import android.widget.EditText;

/**
 * Host-side text prompt for the game's software keyboard (nn::swkbd::ShowKeyboard): shows an EditText dialog
 * with the Android soft keyboard and exposes the result to the native runtime, which polls these static fields.
 */
public final class TextInput {
    private static volatile long activeId;
    private static volatile boolean done;
    private static volatile boolean resultOk;
    private static volatile String resultText = "";

    private TextInput() {}

    public static boolean isDone(long id) {
        return done && activeId == id;
    }

    public static boolean resultOk() {
        return resultOk;
    }

    public static String resultText() {
        return resultText;
    }

    private static void complete(long id, boolean ok, String text) {
        if (done && activeId == id) return;
        resultOk = ok;
        resultText = text == null ? "" : text;
        activeId = id;
        done = true;
    }

    public static void show(final Activity activity, final long id, final String title, final String hint,
                            final String initial, final int maxLen, final boolean password) {
        activeId = id;
        done = false;
        resultOk = false;
        resultText = "";
        activity.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                if (activity.isFinishing() || activity.isDestroyed()) {
                    complete(id, false, "");
                    return;
                }
                final EditText edit = new EditText(activity);
                edit.setSingleLine(true);
                edit.setText(initial == null ? "" : initial);
                edit.setHint(hint == null ? "" : hint);
                edit.setSelection(edit.getText().length());
                if (maxLen > 0) {
                    edit.setFilters(new InputFilter[] { new InputFilter.LengthFilter(maxLen) });
                }
                if (password) {
                    edit.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
                }
                final AlertDialog dialog = new AlertDialog.Builder(activity,
                        android.R.style.Theme_DeviceDefault_Dialog_Alert)
                        .setTitle(title == null || title.isEmpty() ? "P4AU" : title)
                        .setView(edit)
                        .setPositiveButton(android.R.string.ok, new DialogInterface.OnClickListener() {
                            @Override
                            public void onClick(DialogInterface d, int which) {
                                complete(id, true, edit.getText().toString());
                            }
                        })
                        .setNegativeButton(android.R.string.cancel, new DialogInterface.OnClickListener() {
                            @Override
                            public void onClick(DialogInterface d, int which) {
                                complete(id, false, "");
                            }
                        })
                        .setOnCancelListener(new DialogInterface.OnCancelListener() {
                            @Override
                            public void onCancel(DialogInterface d) {
                                complete(id, false, "");
                            }
                        })
                        .create();
                dialog.setOnDismissListener(new DialogInterface.OnDismissListener() {
                    @Override
                    public void onDismiss(DialogInterface d) {
                        complete(id, false, "");
                    }
                });
                dialog.show();
                Window window = dialog.getWindow();
                if (window != null) {
                    window.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_STATE_ALWAYS_VISIBLE
                            | WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE);
                    window.clearFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE
                            | WindowManager.LayoutParams.FLAG_ALT_FOCUSABLE_IM);
                }
                edit.requestFocus();
                edit.postDelayed(new Runnable() {
                    @Override
                    public void run() {
                        if (!edit.isAttachedToWindow()) return;
                        InputMethodManager imm = (InputMethodManager) activity.getSystemService(
                                Context.INPUT_METHOD_SERVICE);
                        if (imm != null) imm.showSoftInput(edit, InputMethodManager.SHOW_IMPLICIT);
                    }
                }, 150);
            }
        });
    }
}
