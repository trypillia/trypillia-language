package org.trypillia.android

import android.os.ProxyFileDescriptorCallback
import android.system.ErrnoException
import android.system.OsConstants

/**
 * Serves one open document to the system as a seekable file, so callers can
 * read and write at any offset instead of streaming through a pipe.
 */
class BoardFile(
    private val name: String,
    private var length: Long,
) : ProxyFileDescriptorCallback() {
    @Volatile
    private var changed = false

    override fun onGetSize(): Long = length

    override fun onRead(offset: Long, size: Int, data: ByteArray): Int {
        try {
            val chunk = Board.call { it.read(name, offset, size.toLong()) }
            System.arraycopy(chunk, 0, data, 0, chunk.size)
            return chunk.size
        } catch (e: Exception) {
            throw errno(e)
        }
    }

    override fun onWrite(offset: Long, size: Int, data: ByteArray): Int {
        try {
            Board.call { it.write(name, offset, data.copyOf(size)) }
        } catch (e: Exception) {
            throw errno(e)
        }
        length = maxOf(length, offset + size)
        changed = true
        return size
    }

    override fun onFsync() {
        // Every write already reached the board.
    }

    override fun onRelease() {
        if (changed) Board.notifyFilesChanged()
    }

    private fun errno(e: Exception): ErrnoException {
        val code = when {
            e.message?.startsWith("ENOENT") == true -> OsConstants.ENOENT
            e.message?.startsWith("ENOSPC") == true -> OsConstants.ENOSPC
            else -> OsConstants.EIO
        }
        return ErrnoException("fs1", code)
    }
}
