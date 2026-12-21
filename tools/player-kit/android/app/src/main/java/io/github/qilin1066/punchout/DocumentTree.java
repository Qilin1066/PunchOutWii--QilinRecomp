package io.github.qilin1066.punchout;

import android.content.ContentResolver;
import android.database.Cursor;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.file.Files;
import java.nio.file.StandardOpenOption;
import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.function.LongConsumer;

final class DocumentTree {
    static final class Entry {
        final String id, name;
        final boolean folder;

        Entry(String id, String name, boolean folder) {
            this.id = id;
            this.name = name;
            this.folder = folder;
        }
    }

    private DocumentTree() {}

    static List<Entry> children(ContentResolver resolver, Uri tree, String parent, boolean ignoreHidden) throws IOException {
        List<Entry> entries = new ArrayList<>();
        Set<String> names = new HashSet<>();
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parent);
        String[] columns = { Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE };
        try (Cursor cursor = resolver.query(children, columns, null, null, null)) {
            if (cursor == null) throw new IOException("Cannot read the chosen folder.");
            while (cursor.moveToNext()) {
                String id = cursor.getString(0), name = cursor.getString(1), mime = cursor.getString(2);
                if (ignoreHidden && name != null && name.startsWith(".") && !name.equals(".") && !name.equals("..")) continue;
                if (id == null || id.isEmpty() || mime == null || mime.isEmpty() || name == null || name.isEmpty() ||
                    name.equals(".") || name.equals("..") || name.contains("/") || name.contains("\\"))
                    throw new IOException("The chosen folder contains an invalid file or directory entry.");
                if (!names.add(name)) throw new IOException("The chosen folder contains duplicate entries named " + name + ".");
                entries.add(new Entry(id, name, Document.MIME_TYPE_DIR.equals(mime)));
            }
        }
        return entries;
    }

    // The bytes the chosen folder's files hold, as its provider tells them (-1 when it doesn't say
    // for one): what a copy needs, looked at before anything is copied.
    static long size(ContentResolver resolver, Uri tree, String parent, boolean ignoreHidden) throws IOException {
        return size(resolver, tree, parent, ignoreHidden, new HashSet<>());
    }
    private static long size(ContentResolver resolver, Uri tree, String parent, boolean ignoreHidden, Set<String> ancestors)
            throws IOException {
        if (!ancestors.add(parent)) throw new IOException("The chosen folder contains a directory loop.");
        try {
            long total = 0;
            Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(tree, parent);
            String[] columns = { Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE, Document.COLUMN_SIZE };
            List<String> folders = new ArrayList<>();
            try (Cursor cursor = resolver.query(children, columns, null, null, null)) {
                if (cursor == null) throw new IOException("Cannot read the chosen folder.");
                while (cursor.moveToNext()) {
                    String id = cursor.getString(0), name = cursor.getString(1), mime = cursor.getString(2);
                    if (ignoreHidden && name != null && name.startsWith(".")) continue;
                    if (id == null) continue;
                    if (Document.MIME_TYPE_DIR.equals(mime)) folders.add(id);
                    else if (cursor.isNull(3)) return -1;
                    else total += Math.max(0, cursor.getLong(3));
                }
            }
            for (String folder : folders) {
                long inside = size(resolver, tree, folder, ignoreHidden, ancestors);
                if (inside < 0) return -1;
                total += inside;
            }
            return total;
        } finally {
            ancestors.remove(parent);
        }
    }

    static long copy(ContentResolver resolver, Uri tree, String parent, File target, long copied, boolean ignoreHidden,
                     long interval, LongConsumer progress) throws IOException {
        return copy(resolver, tree, parent, target, copied, ignoreHidden, interval, progress, new HashSet<>(), new byte[1024 * 1024]);
    }

    private static long copy(ContentResolver resolver, Uri tree, String parent, File target, long copied, boolean ignoreHidden,
                             long interval, LongConsumer progress, Set<String> ancestors, byte[] buffer) throws IOException {
        if (!ancestors.add(parent)) throw new IOException("The chosen folder contains a directory loop.");
        try {
            Files.createDirectory(target.toPath());
            for (Entry entry : children(resolver, tree, parent, ignoreHidden)) {
                File output = new File(target, entry.name);
                if (entry.folder) {
                    copied = copy(resolver, tree, entry.id, output, copied, ignoreHidden, interval, progress, ancestors, buffer);
                    continue;
                }
                Uri document = DocumentsContract.buildDocumentUriUsingTree(tree, entry.id);
                try (InputStream input = resolver.openInputStream(document)) {
                    if (input == null) throw new IOException("Cannot open " + entry.name + ".");
                    try (OutputStream stream = Files.newOutputStream(output.toPath(), StandardOpenOption.CREATE_NEW, StandardOpenOption.WRITE)) {
                        for (int size; (size = input.read(buffer)) != -1;) {
                            stream.write(buffer, 0, size);
                            long before = copied / interval;
                            copied += size;
                            if (copied / interval != before) progress.accept(copied);
                        }
                    }
                }
            }
            return copied;
        } finally {
            ancestors.remove(parent);
        }
    }
}
