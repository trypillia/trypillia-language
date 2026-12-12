package org.trypillia.android

import android.database.Cursor
import android.database.MatrixCursor
import android.os.CancellationSignal
import android.os.ParcelFileDescriptor
import android.provider.DocumentsContract
import android.provider.DocumentsContract.Document
import android.provider.DocumentsContract.Root
import android.provider.DocumentsProvider
import android.webkit.MimeTypeMap
import java.io.FileNotFoundException

/**
 * Exposes the files of a connected Trypillia board to every app that uses the
 * Storage Access Framework, including Total Commander. The board has a single
 * flat directory, so a document id is simply the file name.
 */
class TrypilliaProvider : DocumentsProvider() {
    companion object {
        const val AUTHORITY = "org.trypillia.android.documents"
        const val ROOT_ID = "trypillia"

        /** No file can be called ".", so it is free to name the directory. */
        const val ROOT_DOC_ID = "."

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

    override fun onCreate(): Boolean {
        Board.init(requireNotNull(context))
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
            add(Root.COLUMN_FLAGS, Root.FLAG_SUPPORTS_CREATE or Root.FLAG_LOCAL_ONLY)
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
            val info = io { Board.call { it.stat(documentId) } }
            result.addFile(documentId, info.size, info.modified)
        }
        return result
    }

    override fun queryChildDocuments(
        parentDocumentId: String,
        projection: Array<String>?,
        sortOrder: String?,
    ): Cursor {
        if (parentDocumentId != ROOT_DOC_ID) throw FileNotFoundException("Not a directory")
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
        parentDocumentId == ROOT_DOC_ID && documentId != ROOT_DOC_ID

    override fun openDocument(
        documentId: String,
        mode: String,
        signal: CancellationSignal?,
    ): ParcelFileDescriptor = throw FileNotFoundException("Not implemented yet")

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
            add(Document.COLUMN_DOCUMENT_ID, name)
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
