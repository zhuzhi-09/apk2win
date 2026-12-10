package apk2win.runtime;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardCopyOption;
import java.security.KeyStore;
import java.security.MessageDigest;
import java.security.cert.Certificate;
import java.security.cert.X509Certificate;
import java.util.Base64;
import java.util.Collections;
import java.util.HashSet;
import java.util.Set;

/**
 * Android's trusted CA folder (/system/etc/security/cacerts, /apex/com.android.conscrypt/cacerts),
 * which native TLS stacks read: Dart's SecureSocket loads it into BoringSSL as a hashed
 * directory. It is built from the roots Windows trusts (so a proxy's own CA, if the user
 * installed one, works too): one PEM file per certificate, named by OpenSSL's subject hash, the
 * way c_rehash names them. Both the old (MD5) and the current (SHA-1 of the canonical name)
 * hash get a file, so a lookup with either finds it.
 */
public final class SystemCerts {
    private SystemCerts() {}

    /** Writes the folder from Windows' trusted roots, replacing what was there. Returns the count. */
    public static int write(Path dir) throws Exception {
        KeyStore ks = KeyStore.getInstance("Windows-ROOT");
        ks.load(null, null);
        Path tmp = dir.resolveSibling(dir.getFileName() + ".new");
        deleteTree(tmp);
        Files.createDirectories(tmp);
        Set<String> seen = new HashSet<>();
        int n = 0;
        for (String alias : Collections.list(ks.aliases())) {
            Certificate c = ks.getCertificate(alias);
            if (!(c instanceof X509Certificate x)) continue;
            byte[] der = x.getEncoded();
            if (!seen.add(Base64.getEncoder().encodeToString(MessageDigest.getInstance("SHA-256").digest(der)))) continue;
            byte[] pem = pem(der);
            byte[] subject = x.getSubjectX500Principal().getEncoded();
            for (String hash : new String[] {hex(oldHash(subject)), hex(newHash(subject))}) {
                int i = 0;
                while (Files.exists(tmp.resolve(hash + "." + i))) i++;
                Files.write(tmp.resolve(hash + "." + i), pem);
            }
            n++;
        }
        deleteTree(dir);
        Files.move(tmp, dir, StandardCopyOption.ATOMIC_MOVE);
        return n;
    }

    private static byte[] pem(byte[] der) {
        String b64 = Base64.getMimeEncoder(64, "\n".getBytes(StandardCharsets.US_ASCII)).encodeToString(der);
        return ("-----BEGIN CERTIFICATE-----\n" + b64 + "\n-----END CERTIFICATE-----\n").getBytes(StandardCharsets.US_ASCII);
    }

    private static String hex(long h) {
        return String.format("%08x", h & 0xffffffffL);
    }

    private static long le32(byte[] d) {
        return (d[0] & 0xffL) | (d[1] & 0xffL) << 8 | (d[2] & 0xffL) << 16 | (d[3] & 0xffL) << 24;
    }

    /** X509_NAME_hash_old: MD5 of the DER name. */
    static long oldHash(byte[] subject) throws Exception {
        return le32(MessageDigest.getInstance("MD5").digest(subject));
    }

    /**
     * X509_NAME_hash: SHA-1 of the canonical encoding, which is the name's RDN SETs (without the
     * outer SEQUENCE) with every string value as a UTF8String, trimmed, inner whitespace runs
     * collapsed to one space and ASCII lowercased.
     */
    static long newHash(byte[] subject) throws Exception {
        Der name = new Der(subject, 0);
        ByteArrayOutputStream canon = new ByteArrayOutputStream();
        for (int p = name.body; p < name.end; ) {
            Der set = new Der(subject, p);
            ByteArrayOutputStream rdn = new ByteArrayOutputStream();
            for (int q = set.body; q < set.end; ) {
                Der seq = new Der(subject, q);
                Der oid = new Der(subject, seq.body);
                Der val = new Der(subject, oid.end);
                ByteArrayOutputStream ava = new ByteArrayOutputStream();
                ava.write(subject, oid.start, oid.end - oid.start);
                byte[] v = canonical(val, subject);
                ava.write(v, 0, v.length);
                tlv(rdn, 0x30, ava.toByteArray());
                q = seq.end;
            }
            tlv(canon, 0x31, rdn.toByteArray());
            p = set.end;
        }
        return le32(MessageDigest.getInstance("SHA-1").digest(canon.toByteArray()));
    }

    private static byte[] canonical(Der val, byte[] d) {
        String s;
        switch (val.tag) {
            case 0x0c, 0x13, 0x14, 0x16, 0x1a -> s = new String(d, val.body, val.end - val.body,
                    val.tag == 0x0c ? StandardCharsets.UTF_8 : StandardCharsets.ISO_8859_1);
            case 0x1e -> s = new String(d, val.body, val.end - val.body, StandardCharsets.UTF_16BE);
            case 0x1c -> s = new String(d, val.body, val.end - val.body, java.nio.charset.Charset.forName("UTF-32BE"));
            default -> {
                byte[] raw = new byte[val.end - val.start];
                System.arraycopy(d, val.start, raw, 0, raw.length);
                return raw;
            }
        }
        StringBuilder b = new StringBuilder();
        boolean space = false;
        for (char c : s.strip().toCharArray()) {
            if (c == ' ' || c == '\t' || c == '\n' || c == 0x0b || c == '\f' || c == '\r') {
                space = true;
                continue;
            }
            if (space && b.length() > 0) b.append(' ');
            space = false;
            b.append(c >= 'A' && c <= 'Z' ? (char) (c + 32) : c);
        }
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        tlv(out, 0x0c, b.toString().getBytes(StandardCharsets.UTF_8));
        return out.toByteArray();
    }

    private static void tlv(ByteArrayOutputStream out, int tag, byte[] body) {
        out.write(tag);
        int n = body.length;
        if (n < 0x80) {
            out.write(n);
        } else if (n < 0x100) {
            out.write(0x81);
            out.write(n);
        } else {
            out.write(0x82);
            out.write(n >> 8);
            out.write(n & 0xff);
        }
        out.write(body, 0, n);
    }

    /** One DER element: tag, where its contents start and where it ends. */
    private static final class Der {
        final int tag, start, body, end;

        Der(byte[] d, int at) {
            start = at;
            tag = d[at] & 0xff;
            int len = d[at + 1] & 0xff, p = at + 2;
            if (len >= 0x80) {
                int k = len & 0x7f;
                len = 0;
                for (int i = 0; i < k; i++) len = (len << 8) | (d[p++] & 0xff);
            }
            body = p;
            end = p + len;
        }
    }

    private static void deleteTree(Path p) throws IOException {
        if (!Files.exists(p)) return;
        try (var s = Files.walk(p)) {
            for (Path q : s.sorted(java.util.Comparator.reverseOrder()).toList()) Files.delete(q);
        }
    }
}
