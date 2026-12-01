param(
  [Parameter(Mandatory)][string]$Manifest,
  [Parameter(Mandatory)][string]$Signature
)
$ErrorActionPreference = 'Stop'
# The C# adapter invokes .NET APIs whose Span parameters PowerShell cannot bind.
Add-Type -TypeDefinition @"
using System;
using System.Security.Cryptography;

public static class PieroUpdateSigning
{
    public static byte[] Sign(byte[] privateKey, byte[] manifest, string[] pins)
    {
        using (var key = ECDsa.Create())
        {
            key.ImportPkcs8PrivateKey(privateKey, out int read);
            var point = key.ExportParameters(false);
            if (read != privateKey.Length || point.Curve.Oid.Value != "1.2.840.10045.3.1.7")
                throw new CryptographicException("A named P-256 key is required.");

            var hex = (Convert.ToHexString(point.Q.X) +
                Convert.ToHexString(point.Q.Y)).ToLowerInvariant();
            if (Array.IndexOf(pins, hex) < 0)
                throw new CryptographicException("The public key must be pinned.");

            var format = DSASignatureFormat.IeeeP1363FixedFieldConcatenation;
            var signature = key.SignData(manifest, HashAlgorithmName.SHA256, format);
            using (var publicKey = ECDsa.Create(point))
            {
                if (signature.Length != 64 ||
                    !publicKey.VerifyData(manifest, signature, HashAlgorithmName.SHA256, format))
                    throw new CryptographicException("Signature verification failed.");
            }
            return signature;
        }
    }
}
"@
$keyBytes = $null
try {
  $keyBytes = [Convert]::FromBase64String($env:PIERO_UPDATE_SIGNING_KEY)
  $data = [IO.File]::ReadAllBytes($Manifest)
  $pinned = [IO.File]::ReadAllLines((Join-Path $PSScriptRoot '../packaging/update-keys.txt'))
  $signed = [PieroUpdateSigning]::Sign($keyBytes, $data, $pinned)
  $output = [IO.File]::Open($Signature, [IO.FileMode]::CreateNew)
  try {
    $output.Write($signed, 0, $signed.Length)
  } finally {
    $output.Dispose()
  }
} catch {
  throw 'Update signing failed. Check the secret, pinned public key and package.'
} finally {
  if ($keyBytes) { [Array]::Clear($keyBytes, 0, $keyBytes.Length) }
}
