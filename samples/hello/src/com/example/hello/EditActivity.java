package com.example.hello;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.widget.EditText;

public class EditActivity extends Activity {
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(R.layout.edit);
        final EditText input = findViewById(R.id.input);
        input.requestFocus();
        findViewById(R.id.done).setOnClickListener(v -> {
            setResult(RESULT_OK, new Intent().putExtra("message", input.getText().toString()));
            finish();
        });
    }
}
