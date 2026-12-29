package io.github.p4aurecomp;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Context;
import android.content.DialogInterface;
import android.text.Editable;
import android.text.InputFilter;
import android.text.InputType;
import android.text.TextWatcher;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.EditText;
import android.widget.FrameLayout;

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

    // ---- in-game overlay prompt: no dialog/window, the game renders the box; this invisible EditText only
    // captures text from the system IME / hardware keyboard and exposes it through the static fields above. ----
    private static volatile long overlayId;
    private static volatile String overlayText = "";
    private static volatile boolean overlaySubmit;
    private static volatile boolean overlayCancel;
    private static volatile Activity overlayActivity;
    private static volatile EditText overlayEdit;

    public static String overlayText(long id) {
        return overlayId == id ? overlayText : null;
    }

    public static boolean overlaySubmit(long id) {
        return overlayId == id && overlaySubmit;
    }

    public static boolean overlayCancel(long id) {
        return overlayId == id && overlayCancel;
    }

    public static void overlayBackspace(final long id) {
        if (overlayId != id) return;
        final Activity activity = overlayActivity;
        if (activity == null) return;
        activity.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                EditText edit = overlayEdit;
                if (overlayId != id || edit == null) return;
                Editable s = edit.getText();
                if (s == null || s.length() == 0) return;
                int end = edit.getSelectionEnd();
                if (end < 0 || end > s.length()) end = s.length();
                if (end > 0) s.delete(end - 1, end);
            }
        });
    }

    public static void overlaySetText(final long id, final String text) {
        if (overlayId != id) return;
        final Activity activity = overlayActivity;
        if (activity == null) return;
        final String value = text == null ? "" : text;
        overlayText = value;
        activity.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                EditText edit = overlayEdit;
                if (overlayId != id || edit == null) return;
                if (!value.equals(edit.getText().toString())) {
                    edit.setText(value);
                    edit.setSelection(edit.getText().length());
                }
            }
        });
    }

    public static void showOverlay(final Activity activity, final long id, final String title, final String hint,
                                   final String initial, final int maxLen, final boolean password) {
        overlayId = id;
        overlayText = initial == null ? "" : initial;
        overlaySubmit = false;
        overlayCancel = false;
        overlayActivity = activity;
        activity.runOnUiThread(new Runnable() {
            @Override
            public void run() {
                hideOverlay(id);  // remove any previous overlay view (keeps state)
                overlayId = id;
                overlayText = initial == null ? "" : initial;
                overlaySubmit = false;
                overlayCancel = false;
                if (activity.isFinishing() || activity.isDestroyed()) return;
                final EditText edit = new OverlayEditText(activity);
                overlayEdit = edit;
                edit.setSingleLine(true);
                edit.setBackgroundColor(0);
                edit.setTextColor(0);
                edit.setHintTextColor(0);
                edit.setCursorVisible(false);
                edit.setText(initial == null ? "" : initial);
                edit.setSelection(edit.getText().length());
                if (maxLen > 0) edit.setFilters(new InputFilter[] { new InputFilter.LengthFilter(maxLen) });
                edit.setInputType(password
                        ? (InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD)
                        : (InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS));
                edit.setImeOptions(EditorInfo.IME_ACTION_DONE | EditorInfo.IME_FLAG_NO_EXTRACT_UI);
                edit.setShowSoftInputOnFocus(true);
                edit.setOnEditorActionListener(new android.widget.TextView.OnEditorActionListener() {
                    @Override
                    public boolean onEditorAction(android.widget.TextView v, int actionId, KeyEvent event) {
                        if (actionId == EditorInfo.IME_ACTION_DONE || actionId == EditorInfo.IME_ACTION_GO
                                || actionId == EditorInfo.IME_ACTION_SEND) {
                            overlaySubmit = true;
                            return true;
                        }
                        return false;
                    }
                });
                edit.setOnKeyListener(new View.OnKeyListener() {
                    @Override
                    public boolean onKey(View v, int keyCode, KeyEvent event) {
                        if (event != null && event.getAction() == KeyEvent.ACTION_DOWN
                                && keyCode == KeyEvent.KEYCODE_BACK) {
                            overlayCancel = true;
                            return true;
                        }
                        return false;
                    }
                });
                edit.addTextChangedListener(new TextWatcher() {
                    @Override
                    public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
                    @Override
                    public void onTextChanged(CharSequence s, int start, int before, int count) {}
                    @Override
                    public void afterTextChanged(Editable s) {
                        overlayText = s == null ? "" : s.toString();
                    }
                });
                ViewGroup root = activity.findViewById(android.R.id.content);
                if (root != null)
                    root.addView(edit, new FrameLayout.LayoutParams(1, 1));
                edit.requestFocus();
                edit.postDelayed(new Runnable() {
                    @Override
                    public void run() {
                        if (!edit.isAttachedToWindow()) return;
                        InputMethodManager imm = (InputMethodManager) activity.getSystemService(
                                Context.INPUT_METHOD_SERVICE);
                        if (imm != null) imm.showSoftInput(edit, InputMethodManager.SHOW_IMPLICIT);
                    }
                }, 120);
            }
        });
    }

    public static void hideOverlay(long id) {
        final Activity activity = overlayActivity;
        final EditText edit = overlayEdit;
        if (activity != null) {
            activity.runOnUiThread(new Runnable() {
                @Override
                public void run() {
                    if (edit != null) {
                        InputMethodManager imm = (InputMethodManager) activity.getSystemService(
                                Context.INPUT_METHOD_SERVICE);
                        if (imm != null) imm.hideSoftInputFromWindow(edit.getWindowToken(), 0);
                        ViewGroup parent = (ViewGroup) edit.getParent();
                        if (parent != null) parent.removeView(edit);
                        edit.clearFocus();
                    }
                }
            });
        }
        if (overlayId == id) overlayEdit = null;
    }

    private static final class OverlayEditText extends EditText {
        OverlayEditText(Context context) {
            super(context);
        }

        @Override
        public boolean onKeyPreIme(int keyCode, KeyEvent event) {
            if (keyCode == KeyEvent.KEYCODE_BACK && event != null && event.getAction() == KeyEvent.ACTION_DOWN) {
                overlayCancel = true;
                return true;
            }
            return super.onKeyPreIme(keyCode, event);
        }
    }
}
