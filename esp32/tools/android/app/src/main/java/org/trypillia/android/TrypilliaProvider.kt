package org.trypillia.android

import android.database.Cursor
import android.database.MatrixCursor
import android.os.CancellationSignal
import android.os.Handler
import android.os.HandlerThread
import android.os.ParcelFileDescriptor
import android.os.storage.StorageManager
import android.provider.DocumentsContract
import android.provider.DocumentsContract.Document
import android.provider.DocumentsContract.Root
import android.provider.DocumentsProvider
import android.webkit.MimeTypeMap
import org.trypillia.drive.Device
import java.io.FileNotFoundException

/**
 * Exposes the files of a connected Trypillia board to every app that uses the
 * Storage Access Framework, including Total Commander. The board has a single
 * flat directory, so a file's document id is "/" followed by its name.
 */
class TrypilliaProvider : DocumentsProvider() {
    companion object {
        const val AUTHORITY = "org.trypillia.android.documents"
        const val ROOT_ID = "trypillia"

        /**
         * Total Commander shows this id, as encoded in the tree URI, as the
         * name of the location. File ids start with "/", so none can equal it.
         */
        const val ROOT_DOC_ID = "Trypillia"
        private const val FILE_PREFIX = "/"

        private const val MAX_NAME_BYTES = 30
        private const val MAX_ATTEMPTS = 99

        private val ROOT_PROJECTION = arrayOf(
            Root.COLUMN_ROOT_ID,
            Root.COLUMN_FLAGS,
            Root.COLUMN_ICON,
            Root.COLUMN_TITLE,
            Root.COLUMN_SUMMARY,
            Root.COLUMN_DOCUMENT_ID,
            Root.COLUMN_AVAILABLE_BYTES,
        )

        private val DOCUMENT_PROJECTION = arrayOf(
            Document.COLUMN_DOCUMENT_ID,
            Document.COLUMN_MIME_TYPE,
            Document.COLUMN_DISPLAY_NAME,
            Document.COLUMN_LAST_MODIFIED,
            Document.COLUMN_FLAGS,
            Document.COLUMN_SIZE,
        )
    }

    /** Proxy file callbacks run here, off the binder threads. */
    private val handler: Handler by lazy {
        Handler(HandlerThread("trypillia-io").apply { start() }.looper)
    }

    override fun onCreate(): Boolean {
        Board.init(requireNotNull(context))
        // The process may start with the board already plugged in.
        Board.connectAsync()
        return true
    }

    override fun queryRoots(projection: Array<String>?): Cursor {
        val result = MatrixCursor(projection ?: ROOT_PROJECTION)
        // Without a board there is nothing to browse, so the root disappears.
        if (!Board.isConnected) return result
        val ctx = requireNotNull(context)
        val free = try {
            Board.call { it.space().free }
        } catch (_: Exception) {
            -1L
        }
        result.newRow().apply {
            add(Root.COLUMN_ROOT_ID, ROOT_ID)
            add(
                Root.COLUMN_FLAGS,
                Root.FLAG_SUPPORTS_CREATE or Root.FLAG_SUPPORTS_IS_CHILD or Root.FLAG_LOCAL_ONLY,
            )
            add(Root.COLUMN_ICON, R.drawable.ic_drive)
            add(Root.COLUMN_TITLE, ctx.getString(R.string.root_title))
            add(Root.COLUMN_SUMMARY, ctx.getString(R.string.root_summary))
            add(Root.COLUMN_DOCUMENT_ID, ROOT_DOC_ID)
            if (free >= 0) add(Root.COLUMN_AVAILABLE_BYTES, free)
        }
        return result
    }

    override fun queryDocument(documentId: String, projection: Array<String>?): Cursor {
        val result = MatrixCursor(projection ?: DOCUMENT_PROJECTION)
        if (documentId == ROOT_DOC_ID) {
            result.addDirectory()
        } else {
            val name = fileName(documentId)
            val info = io { Board.call { it.stat(name) } }
            result.addFile(name, info.size, info.modified)
        }
        return result
    }

    override fun queryChildDocuments(
        parentDocumentId: String,
        projection: Array<String>?,
        sortOrder: String?,
    ): Cursor {
        if (parentDocumentId != ROOT_DOC_ID) throw FileNotFoundException("Not a directory")
        // Lets a refresh in the file manager bring a lost connection back.
        Board.connect()
        val listing = io { Board.call { it.list() } }
        val result = MatrixCursor(projection ?: DOCUMENT_PROJECTION)
        for (i in 0 until listing.count()) {
            result.addFile(listing.name(i), listing.size(i), listing.modified(i))
        }
        result.setNotificationUri(
            requireNotNull(context).contentResolver,
            DocumentsContract.buildChildDocumentsUri(AUTHORITY, parentDocumentId),
        )
        return result
    }

    override fun isChildDocument(parentDocumentId: String, documentId: String): Boolean =
        parentDocumentId == ROOT_DOC_ID && documentId.startsWith(FILE_PREFIX)

    override fun createDocument(parentDocumentId: String, mimeType: String, displayName: String): String {
        if (parentDocumentId != ROOT_DOC_ID) throw FileNotFoundException("Not a directory")
        if (mimeType == Document.MIME_TYPE_DIR) {
            throw FileNotFoundException("The board has no sub-directories")
        }
        val name = io { Board.call { createUnique(it, displayName) } }
        Board.notifyFilesChanged()
        return FILE_PREFIX + name
    }

    override fun deleteDocument(documentId: String) {
        val name = fileName(documentId)
        io { Board.call { it.remove(name) } }
        Board.notifyFilesChanged()
    }

    override fun renameDocument(documentId: String, displayName: String): String {
        val name = fileName(documentId)
        io { Board.call { it.rename(name, displayName) } }
        Board.notifyFilesChanged()
        return FILE_PREFIX + displayName
    }

    /**
     * Creates the file, picking "name (1).ext" and so on when the name is
     * taken. Names are limited to [MAX_NAME_BYTES] bytes by the firmware.
     */
    private fun createUnique(dev: Device, wanted: String): String {
        val dot = wanted.lastIndexOf('.')
        val stem = if (dot > 0) wanted.substring(0, dot) else wanted
        val extension = if (dot > 0) wanted.substring(dot) else ""
        for (attempt in 0..MAX_ATTEMPTS) {
            val tail = if (attempt == 0) extension else " ($attempt)$extension"
            val candidate = fit(stem, tail)
            try {
                dev.create(candidate)
                return candidate
            } catch (e: Exception) {
                if (e.message?.startsWith("EEXIST") != true) throw e
            }
        }
        throw FileNotFoundException("No free name for $wanted")
    }

    private fun fit(stem: String, tail: String): String {
        var head = stem
        while (head.isNotEmpty() && (head + tail).toByteArray(Charsets.UTF_8).size > MAX_NAME_BYTES) {
            head = head.dropLast(1)
        }
        return head + tail
    }

    override fun openDocument(
        documentId: String,
        mode: String,
        signal: CancellationSignal?,
    ): ParcelFileDescriptor {
        val name = fileName(documentId)
        val size = io {
            Board.call { dev ->
                val info = dev.stat(name)
                if (mode.contains('w') && mode.contains('t')) {
                    dev.truncate(name, 0)
                    0L
                } else {
                    info.size
                }
            }
        }
        val storage = requireNotNull(context).getSystemService(StorageManager::class.java)
        return io {
            storage.openProxyFileDescriptor(
                ParcelFileDescriptor.parseMode(mode),
                BoardFile(name, size),
                handler,
            )
        }
    }

    /** The name of the file behind a document id; the root is not a file. */
    private fun fileName(documentId: String): String {
        if (!documentId.startsWith(FILE_PREFIX)) throw FileNotFoundException("Not a file")
        return documentId.removePrefix(FILE_PREFIX)
    }

    private fun MatrixCursor.addDirectory() {
        newRow().apply {
            add(Document.COLUMN_DOCUMENT_ID, ROOT_DOC_ID)
            add(Document.COLUMN_DISPLAY_NAME, requireNotNull(context).getString(R.string.root_title))
            add(Document.COLUMN_MIME_TYPE, Document.MIME_TYPE_DIR)
            add(Document.COLUMN_FLAGS, Document.FLAG_DIR_SUPPORTS_CREATE)
        }
    }

    private fun MatrixCursor.addFile(name: String, size: Long, modifiedSeconds: Long) {
        newRow().apply {
            add(Document.COLUMN_DOCUMENT_ID, FILE_PREFIX + name)
            add(Document.COLUMN_DISPLAY_NAME, name)
            add(Document.COLUMN_MIME_TYPE, mimeOf(name))
            add(Document.COLUMN_SIZE, size)
            add(Document.COLUMN_LAST_MODIFIED, modifiedSeconds * 1000)
            add(
                Document.COLUMN_FLAGS,
                Document.FLAG_SUPPORTS_WRITE or Document.FLAG_SUPPORTS_DELETE or Document.FLAG_SUPPORTS_RENAME,
            )
        }
    }

    private fun mimeOf(name: String): String {
        val extension = name.substringAfterLast('.', "").lowercase()
        return MimeTypeMap.getSingleton().getMimeTypeFromExtension(extension)
            ?: "application/octet-stream"
    }

    /**
     * Provider calls may only fail with FileNotFoundException across the
     * binder, so every board error is reported as one.
     */
    private inline fun <T> io(block: () -> T): T = try {
        block()
    } catch (e: FileNotFoundException) {
        throw e
    } catch (e: Exception) {
        throw FileNotFoundException(e.message ?: "I/O error")
    }
}
