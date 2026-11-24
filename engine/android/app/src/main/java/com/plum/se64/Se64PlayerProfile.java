package com.plum.se64;

import java.io.File;
import java.io.IOException;
import java.nio.file.Files;

/* No Android dependencies: exercise the production path policy on HOST.
 * Canonicalize the platform files-dir alias; never follow a symlink inside
 * the private profile tree. Existing saves/INIs are never opened or changed. */
final class Se64PlayerProfile {
    private Se64PlayerProfile() {}
    static File prepare(File filesDir, String name) throws IOException {
        if (name == null || !name.matches("[a-z0-9][a-z0-9_-]{0,47}"))
            throw new IOException("Invalid player profile name");
        File files = filesDir.getCanonicalFile();
        if (!files.isDirectory()) throw new IOException("Private app files directory is unavailable");
        File profiles = directory(files, "profiles");
        File root = directory(profiles, name);
        File documents = directory(root, "Documents");
        File games = directory(documents, "My Games");
        File local = directory(root, "LocalAppData");
        for (String edition : new String[]{"Skyrim Special Edition", "Skyrim Special Edition GOG"}) {
            directory(directory(games, edition), "Saves");
            directory(local, edition);
        }
        return root;
    }
    private static File directory(File parent, String name) throws IOException {
        File child = new File(parent, name);
        if (Files.isSymbolicLink(child.toPath()))
            throw new IOException("Player profile contains a symbolic link: " + child);
        if (!child.isDirectory() && !child.mkdir())
            throw new IOException("Cannot create player profile directory: " + child);
        if (Files.isSymbolicLink(child.toPath()) || !child.getCanonicalFile().equals(child)
                || !child.canRead() || !child.canWrite())
            throw new IOException("Player profile directory is inaccessible: " + child);
        return child;
    }
}
