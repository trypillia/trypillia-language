package org.trypillia.android

import android.app.Activity
import android.content.ActivityNotFoundException
import android.content.Intent
import android.os.Bundle
import android.provider.DocumentsContract
import android.widget.Button
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast

/** Shows the connection state and offers a manual connect button. */
class MainActivity : Activity() {
    private lateinit var status: TextView
    private val listener: () -> Unit = { runOnUiThread { refresh() } }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        Board.init(this)
        val padding = (16 * resources.displayMetrics.density).toInt()
        status = TextView(this).apply { textSize = 18f }
        val connect = Button(this).apply {
            setText(R.string.connect)
            setOnClickListener { Board.connectAsync() }
        }
        val openFiles = Button(this).apply {
            setText(R.string.open_files)
            setOnClickListener { openFiles() }
        }
        setContentView(
            LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                setPadding(padding, padding, padding, padding)
                addView(status)
                addView(connect)
                addView(openFiles)
            },
        )
    }

    override fun onStart() {
        super.onStart()
        Board.addListener(listener)
        refresh()
    }

    override fun onStop() {
        Board.removeListener(listener)
        super.onStop()
    }

    private fun refresh() {
        val error = Board.lastError
        status.text = when {
            Board.isConnected -> getString(R.string.status_connected)
            error != null -> getString(R.string.status_error, error)
            else -> getString(R.string.status_disconnected)
        }
    }

    private fun openFiles() {
        val root = DocumentsContract.buildRootUri(TrypilliaProvider.AUTHORITY, TrypilliaProvider.ROOT_ID)
        val intent = Intent(Intent.ACTION_VIEW).setDataAndType(root, DocumentsContract.Root.MIME_TYPE_ITEM)
        try {
            startActivity(intent)
        } catch (_: ActivityNotFoundException) {
            Toast.makeText(this, R.string.no_file_manager, Toast.LENGTH_LONG).show()
        }
    }
}
