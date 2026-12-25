/*
 * Copyright (C) 2026 PaperMC Contributors
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

package io.papermc.crumple.verify;

import io.netty.buffer.ByteBuf;
import io.netty.buffer.ByteBufUtil;
import io.netty.buffer.Unpooled;
import io.papermc.crumple.Crumple;
import io.papermc.crumple.CrumpleImplementation;
import io.papermc.crumple.CrumpleLoadFailure;
import io.papermc.crumple.CrumpleLoadResult;
import io.papermc.crumple.CrumpleOptions;
import io.papermc.crumple.compression.CrumpleCompressor;
import io.papermc.crumple.compression.CrumpleCompressorFactory;
import io.papermc.crumple.encryption.CrumpleCipher;
import io.papermc.crumple.encryption.CrumpleCipherFactory;
import java.util.Arrays;
import java.util.HexFormat;
import java.util.Random;
import javax.crypto.spec.SecretKeySpec;

/**
 * Loads crumple from the packaged jar and checks that the expected native variants were picked
 * and actually work. Run by {@code build-support/verify-natives.sh} on each supported platform.
 */
public final class VerifyNatives {

  // NIST SP 800-38A, F.3.7 (CFB8-AES128.Encrypt)
  private static final HexFormat HEX = HexFormat.of();
  private static final byte[] NIST_KEY = HEX.parseHex("2b7e151628aed2a6abf7158809cf4f3c");
  private static final byte[] NIST_IV = HEX.parseHex("000102030405060708090a0b0c0d0e0f");
  private static final byte[] NIST_PLAINTEXT = HEX.parseHex("6bc1bee22e409f96e93d7e117393172aae2d");
  private static final byte[] NIST_CIPHERTEXT = HEX.parseHex("3b79424c9c0dd436bace9e0ed4586a4f32b9");

  private VerifyNatives() {
  }

  /**
   * Entry point.
   *
   * @param args the expected compression and encryption variant names, and optionally
   *     {@code no-aesni} to load crumple with the AES-NI library disabled
   * @throws Exception if a codec fails unexpectedly
   */
  public static void main(String[] args) throws Exception {
    boolean noAesNi = args.length == 3 && args[2].equals("no-aesni");
    if (args.length != 2 && !noAesNi) {
      System.err.println(
          "usage: VerifyNatives <expected compression> <expected encryption> [no-aesni]");
      System.exit(2);
    }

    CrumpleLoadResult result = Crumple.load(
        CrumpleOptions.defaults().withAesNiEnabled(!noAesNi));
    System.out.println("compression: " + result.compress().name());
    System.out.println("encryption:  " + result.cipher().name());
    for (CrumpleLoadFailure failure : result.failures()) {
      System.out.println("skipped:     " + failure);
    }

    boolean ok = expect("compression", args[0], result.compress());
    ok &= expect("encryption", args[1], result.cipher());
    if (ok) {
      ok = compressionRoundTrips(result.compress().factory());
      ok &= cipherMatchesNist(result.cipher().factory());
    }
    if (!ok) {
      System.exit(1);
    }
    System.out.println("OK");
  }

  private static boolean expect(String feature, String expected, CrumpleImplementation<?> actual) {
    if (actual.isNative() && actual.name().equals(expected)) {
      return true;
    }
    System.err.println("FAIL: expected native " + feature + " '" + expected + "', got '"
        + actual.name() + "'" + (actual.isNative() ? "" : " (Java fallback)"));
    return false;
  }

  private static boolean compressionRoundTrips(CrumpleCompressorFactory factory)
      throws Exception {
    byte[] data = new byte[1 << 16];
    new Random(1).nextBytes(data);
    Arrays.fill(data, 0, data.length / 2, (byte) 'a'); // something to actually compress

    ByteBuf source = Unpooled.directBuffer(data.length).writeBytes(data);
    ByteBuf compressed = Unpooled.directBuffer();
    ByteBuf decompressed = Unpooled.directBuffer(data.length);
    try (CrumpleCompressor compressor = factory.create(-1)) {
      compressor.deflate(source, compressed);
      compressor.inflate(compressed, decompressed, data.length);
      if (!Arrays.equals(data, ByteBufUtil.getBytes(decompressed))) {
        System.err.println("FAIL: compression round trip changed the data");
        return false;
      }
      return true;
    } finally {
      source.release();
      compressed.release();
      decompressed.release();
    }
  }

  private static boolean cipherMatchesNist(CrumpleCipherFactory factory) throws Exception {
    SecretKeySpec key = new SecretKeySpec(NIST_KEY, "AES");
    ByteBuf buf = Unpooled.directBuffer(NIST_PLAINTEXT.length).writeBytes(NIST_PLAINTEXT);
    try (CrumpleCipher encrypt = factory.forEncryption(key, NIST_IV);
        CrumpleCipher decrypt = factory.forDecryption(key, NIST_IV)) {
      encrypt.process(buf);
      if (!Arrays.equals(NIST_CIPHERTEXT, ByteBufUtil.getBytes(buf))) {
        System.err.println("FAIL: encryption does not match the NIST AES-CFB8 test vector");
        return false;
      }
      decrypt.process(buf);
      if (!Arrays.equals(NIST_PLAINTEXT, ByteBufUtil.getBytes(buf))) {
        System.err.println("FAIL: decryption does not match the NIST AES-CFB8 test vector");
        return false;
      }
      return true;
    } finally {
      buf.release();
    }
  }
}
