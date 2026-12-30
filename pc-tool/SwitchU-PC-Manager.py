# -*- coding: utf-8 -*-
import base64
import struct
import zlib
import ftplib
import hashlib
import html
import http.client
import re
import socket
import ssl
import io
import json
import os
import queue
import subprocess
import sys
import tempfile
import threading
import time
import unicodedata
import urllib.parse
import urllib.request
import tkinter as tk
from tkinter import ttk, filedialog, messagebox
from PIL import Image, ImageTk, PngImagePlugin

HERE = os.path.dirname(sys.executable) if getattr(sys, "frozen", False) else os.path.dirname(os.path.abspath(__file__))
CFG = os.path.join(HERE, "config.json")
THUMB_DIR = os.path.join(HERE, "thumb-cache")
API = "https://www.steamgriddb.com/api/v2"
_META_LOCK = threading.Lock()
KINDS = [("图标", "icon"), ("海报", "poster"), ("头图", "hero"), ("宽幅海报", "gridWide"), ("宽幅头图", "wideHero"), ("标志", "logo")]
GLOBAL_KINDS = [("壁纸", "wallpaper"), ("锁屏", "lockscreen")]
THEME_SLOTS = [("壁纸", "home_land", 1280, 720), ("锁屏", "lock_land", 1280, 720),
               ("竖屏壁纸", "home_port", 720, 1280), ("竖屏锁屏", "lock_port", 720, 1280)]
THEME_FILES = {k: (w, h) for _, k, w, h in THEME_SLOTS}
SEARCH_KINDS = KINDS + [("自定义", "custom")]
KIND_ORDER = [k for _, k in KINDS]
FILES = {"icon": "icon.img", "poster": "poster.img", "hero": "hero.img",
         "gridWide": "gridwide.img", "wideHero": "widehero.img", "logo": "logo.img"}
FLAGS = {"icon": ("icon", "selectedIconId"), "poster": ("poster", "selectedPosterId"),
         "hero": ("hero", "selectedHeroId"), "gridWide": ("gridWide", "selectedGridWideId"),
         "wideHero": ("wideHero", "selectedWideHeroId"), "logo": ("logo", "selectedLogoId")}
WIDE_SPANS = {(2, 1), (4, 2), (4, 1), (3, 2), (3, 1)}
TALL_SPANS = {(2, 3), (1, 2), (1, 3)}
KIND_LABEL = {k: l for l, k in KINDS}
GAME_COL_W = 120
KIND_COL_W = 84
LIST_THUMB = (78, 46)
STRIP_THUMB = (104, 58)
GRID_THUMB = (236, 140)
BG = "#0c101b"; PANEL = "#141b2b"; CARD = "#182135"; CARD2 = "#202d44"; LINE = "#2c3951"
TEXT = "#edf3ff"; MUTED = "#a2b1ca"; ACC = "#71dfc3"; ACC2 = "#52bca5"; SELBG = "#17403e"; ROWBG = "#141d30"; HOVER = "#233149"

# ---------------------------------------------------------------------------
# MTP bridge: one persistent PowerShell process using Shell.Application COM.
# Protocol on stdin/stdout:  "<id>|<b64 action>|<b64 path>|<b64 local>"
# response:                  "<id>|<b64 json {ok,data,err}>"
# ---------------------------------------------------------------------------
PS_WORKER = r'''param([string]$DevB64 = "")
$ErrorActionPreference = "Stop"
$ProgressPreference = "SilentlyContinue"
try { [Console]::OutputEncoding = [System.Text.Encoding]::UTF8 } catch {}
$script:sh = New-Object -ComObject Shell.Application
if (-not ('SU.FileOps' -as [type])) {
  Add-Type -TypeDefinition @"
using System;
using System.Runtime.InteropServices;
namespace SU {
  [ComImport, Guid("43826d1e-e718-42ee-bc55-a1e261c37bfe"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
  public interface IShellItem {
    void BindToHandler(IntPtr pbc, ref Guid bhid, ref Guid riid, out IntPtr ppv);
    void GetParent(out IShellItem ppsi);
    void GetDisplayName(uint sigdnName, out IntPtr ppszName);
    void GetAttributes(uint sfgaoMask, out uint psfgaoAttribs);
    void Compare(IShellItem psi, uint hint, out int piOrder);
  }
  [ComImport, Guid("947aab5f-0a5c-4c13-b4d6-4bf7836fc9f8"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
  public interface IFileOperation {
    [PreserveSig] int Advise(IntPtr pfops, out uint pdwCookie);
    [PreserveSig] int Unadvise(uint dwCookie);
    [PreserveSig] int SetOperationFlags(uint dwOperationFlags);
    [PreserveSig] int SetProgressMessage([MarshalAs(UnmanagedType.LPWStr)] string pszMessage);
    [PreserveSig] int SetProgressDialog(IntPtr popd);
    [PreserveSig] int SetProperties(IntPtr pproparray);
    [PreserveSig] int SetOwnerWindow(IntPtr hwndOwner);
    [PreserveSig] int ApplyPropertiesToItem(IShellItem psiItem);
    [PreserveSig] int ApplyPropertiesToItems(IntPtr punkItems);
    [PreserveSig] int RenameItem(IShellItem psiItem, [MarshalAs(UnmanagedType.LPWStr)] string pszNewName, IntPtr pfopsItem);
    [PreserveSig] int RenameItems(IntPtr pUnkItem);
    [PreserveSig] int MoveItem(IShellItem psiItem, IShellItem psiDestinationFolder, [MarshalAs(UnmanagedType.LPWStr)] string pszNewName, IntPtr pfopsItem);
    [PreserveSig] int MoveItems(IntPtr punkItems, IShellItem psiDestinationFolder);
    [PreserveSig] int CopyItem(IShellItem psiItem, IShellItem psiDestinationFolder, [MarshalAs(UnmanagedType.LPWStr)] string pszCopyName, IntPtr pfopsItem);
    [PreserveSig] int CopyItems(IntPtr punkItems, IShellItem psiDestinationFolder);
    [PreserveSig] int DeleteItem(IShellItem psiItem, IntPtr pfopsItem);
    [PreserveSig] int DeleteItems(IntPtr punkItems);
    [PreserveSig] int NewItem(IShellItem psiDestinationFolder, uint dwFileAttributes, [MarshalAs(UnmanagedType.LPWStr)] string pszName, [MarshalAs(UnmanagedType.LPWStr)] string pszTemplateName, IntPtr pfopsItem);
    [PreserveSig] int PerformOperations();
    [PreserveSig] int GetAnyOperationsAborted(out int pfAnyOperationsAborted);
  }
  public static class FileOps {
    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    static extern int SHCreateItemFromParsingName(string pszPath, IntPtr pbc, ref Guid riid, out IShellItem ppv);
    [DllImport("shell32.dll")]
    static extern int SHGetIDListFromObject([MarshalAs(UnmanagedType.IUnknown)] object obj, out IntPtr pidl);
    [DllImport("shell32.dll")]
    static extern int SHCreateItemFromIDList(IntPtr pidl, ref Guid iid, out IShellItem item);
    static IShellItem ShellItem(object obj, string path) {
      Guid iid = typeof(IShellItem).GUID;
      IShellItem item;
      IntPtr pidl;
      if (SHGetIDListFromObject(obj, out pidl) == 0) {
        try {
          if (SHCreateItemFromIDList(pidl, ref iid, out item) == 0) return item;
        } finally { Marshal.FreeCoTaskMem(pidl); }
      }
      Marshal.ThrowExceptionForHR(SHCreateItemFromParsingName(path, IntPtr.Zero, ref iid, out item));
      return item;
    }
    // BHID_Stream reads the device resource directly without Explorer copy UI.
    public static void ReadStream(object source, string path, string dest, long expected) {
      IShellItem item = ShellItem(source, path);
      Guid handler = new Guid("1cebb3ab-7c10-499a-a417-92ca16c4cb83");
      Guid iid = typeof(System.Runtime.InteropServices.ComTypes.IStream).GUID;
      IntPtr raw = IntPtr.Zero, count = Marshal.AllocCoTaskMem(4);
      System.Runtime.InteropServices.ComTypes.IStream stream = null;
      try {
        item.BindToHandler(IntPtr.Zero, ref handler, ref iid, out raw);
        stream = (System.Runtime.InteropServices.ComTypes.IStream)Marshal.GetObjectForIUnknown(raw);
        using (var file = new System.IO.FileStream(dest, System.IO.FileMode.CreateNew, System.IO.FileAccess.Write)) {
          byte[] bytes = new byte[65536];
          while (expected <= 0 || file.Length < expected) {
            Marshal.WriteInt32(count, 0);
            int request = expected > 0 ? (int)Math.Min(expected - file.Length, bytes.Length) : bytes.Length;
            stream.Read(bytes, request, count);
            int n = Marshal.ReadInt32(count);
            if (n == 0) break;
            file.Write(bytes, 0, n);
          }
          if (expected > 0 && file.Length != expected) throw new System.IO.IOException("Incomplete USB transfer");
        }
      } finally {
        if (stream != null) Marshal.ReleaseComObject(stream);
        if (raw != IntPtr.Zero) Marshal.Release(raw);
        Marshal.FreeCoTaskMem(count);
        Marshal.ReleaseComObject(item);
      }
    }
    public static int DeleteSilent(string parsingName) {
      Guid iid = new Guid("43826d1e-e718-42ee-bc55-a1e261c37bfe");
      IShellItem item;
      int hr = SHCreateItemFromParsingName(parsingName, IntPtr.Zero, ref iid, out item);
      if (hr != 0) return hr;
      Guid clsid = new Guid("3ad05575-8857-4850-9277-11b85bdb8e09");
      object obj = Activator.CreateInstance(Type.GetTypeFromCLSID(clsid));
      IFileOperation fo = (IFileOperation)obj;
      fo.SetOperationFlags(0x4 | 0x10 | 0x200 | 0x400);
      fo.DeleteItem(item, IntPtr.Zero);
      return fo.PerformOperations();
    }
    public static int RenameSilent(string parsingName, string newName) {
      Guid iid = new Guid("43826d1e-e718-42ee-bc55-a1e261c37bfe");
      IShellItem item;
      int hr = SHCreateItemFromParsingName(parsingName, IntPtr.Zero, ref iid, out item);
      if (hr != 0) return hr;
      Guid clsid = new Guid("3ad05575-8857-4850-9277-11b85bdb8e09");
      object obj = Activator.CreateInstance(Type.GetTypeFromCLSID(clsid));
      IFileOperation fo = (IFileOperation)obj;
      fo.SetOperationFlags(0x4 | 0x10 | 0x200 | 0x400);
      fo.RenameItem(item, newName, IntPtr.Zero);
      return fo.PerformOperations();
    }
    public static void Upload(string srcPath, object folder, string path, string destName) {
      Guid iid = typeof(IShellItem).GUID;
      IShellItem src;
      Marshal.ThrowExceptionForHR(SHCreateItemFromParsingName(srcPath, IntPtr.Zero, ref iid, out src));
      IShellItem dst = null;
      IFileOperation fo = null;
      try {
        dst = ShellItem(folder, path);
        fo = (IFileOperation)Activator.CreateInstance(Type.GetTypeFromCLSID(new Guid("3ad05575-8857-4850-9277-11b85bdb8e09")));
        // FOF_NO_UI | FOFX_EARLYFAILURE: report errors to the manager instead of creating dialogs.
        Marshal.ThrowExceptionForHR(fo.SetOperationFlags(0x614 | 0x100000));
        Marshal.ThrowExceptionForHR(fo.CopyItem(src, dst, destName, IntPtr.Zero));
        Marshal.ThrowExceptionForHR(fo.PerformOperations());
        int aborted;
        Marshal.ThrowExceptionForHR(fo.GetAnyOperationsAborted(out aborted));
        if (aborted != 0) throw new System.IO.IOException("USB upload cancelled");
      } finally {
        if (fo != null) Marshal.ReleaseComObject(fo);
        if (dst != null) Marshal.ReleaseComObject(dst);
        Marshal.ReleaseComObject(src);
      }
    }
  }
}
"@
}
$script:devFilter = ""
if ($DevB64 -ne "") {
  try { $script:devFilter = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($DevB64)) } catch {}
}
$script:rootItem = $null
$script:rootFolder = $null
$script:rootBase = ""
$script:rootName = ""

function Dec([string]$b) {
  if ($b -eq "") { return "" }
  return [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($b))
}
function Enc([string]$s) {
  return [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($s))
}
function SendResp([string]$id, [bool]$ok, $data, [string]$err) {
  $o = @{ ok = $ok; data = $data; err = $err }
  $j = ConvertTo-Json -InputObject $o -Compress -Depth 8
  [Console]::Out.WriteLine($id + "|" + (Enc $j))
  [Console]::Out.Flush()
}
function Get-Items($folder) {
  if ($null -eq $folder) { return @() }
  try { return @($folder.Items()) } catch { return @() }
}
function Get-NameOf($item) {
  try {
    if (-not $item.IsFolder) {
      $actual = [string]$item.ExtendedProperty('System.FileName')
      if ($actual) { return $actual }
    }
  } catch {}
  try { return [string]$item.Name } catch { return '' }
}
function Get-SizeOf($item) {
  try {
    $size = $item.ExtendedProperty('System.Size')
    if ($null -ne $size) { return [long]$size }
  } catch {}
  try { return [long]$item.Size } catch { return 0 }
}
function Test-RootFolder($folder) {
  for ($t = 0; $t -lt 4; $t++) {
    foreach ($c in (Get-Items $folder)) {
      $n = Get-NameOf $c
      if ($n -eq "config" -or $n -eq "Nintendo" -or $n -eq "atmosphere" -or $n -eq "switch") { return $true }
    }
    Start-Sleep -Milliseconds 250
  }
  return $false
}
function Set-Root($item, $folder, [string]$base) {
  $script:rootItem = $item
  $script:rootFolder = $folder
  $script:rootBase = $base
  $script:rootName = Get-NameOf $item
}
function Find-StorageRoot($folder, [string]$prefix, [int]$depth) {
  if (Test-RootFolder $folder) { return @{ folder = $folder; base = $prefix } }
  if ($depth -le 0) { return $null }
  foreach ($kid in (Get-Items $folder)) {
    $kf = $null
    try { if ($kid.IsFolder) { $kf = $kid.GetFolder } } catch {}
    if ($null -eq $kf) { continue }
    $nm = Get-NameOf $kid
    $pref = $prefix
    if ($pref -eq "") { $pref = $nm } else { $pref = $pref + "/" + $nm }
    $r = Find-StorageRoot $kf $pref ($depth - 1)
    if ($null -ne $r) { return $r }
  }
  return $null
}
function Find-Root {
  if ($null -ne $script:rootFolder) { return }
  $lastSeen = @()
  for ($attempt = 0; $attempt -lt 3; $attempt++) {
    $pc = $null
    try { $pc = $script:sh.NameSpace(17) } catch {}
    $items = @()
    if ($null -ne $pc) { try { $items = @($pc.Items()) } catch {} }
    $seen = @()
    foreach ($it in $items) {
      $nm = Get-NameOf $it
      $tp = ""; try { $tp = [string]$it.Type } catch {}
      $pth = ""; try { $pth = [string]$it.Path } catch {}
      $seen += ($nm + " [" + $tp + "]")
      if ($script:devFilter -eq "" -and $attempt -eq 0 -and $nm -notlike "*Switch*") { continue }
      if ($script:devFilter -ne "" -and ($nm -notlike ("*" + $script:devFilter + "*"))) { continue }
      if ($pth -match "^[A-Za-z]:\\") { continue }
      $f = $null; try { $f = $it.GetFolder } catch {}
      if ($null -eq $f) { continue }
      $r = Find-StorageRoot $f "" 2
      if ($null -ne $r) { Set-Root $it $r.folder $r.base; return }
    }
    $lastSeen = $seen
    Start-Sleep -Milliseconds 600
  }
  throw ("No MTP device found. Make sure the Switch is unlocked and MTP is running. This PC items: " + ($lastSeen -join "; "))
}
function Get-SubFolder($folder, [string]$name, [string]$rel) {
  for ($t = 0; $t -lt 4; $t++) {
    foreach ($c in (Get-Items $folder)) {
      if ((Get-NameOf $c) -eq $name) {
        $isDir = $false; try { $isDir = [bool]$c.IsFolder } catch {}
        if ($isDir) { try { return $c.GetFolder } catch {} }
      }
    }
    Start-Sleep -Milliseconds 250
  }
  $avail = @()
  foreach ($c in (Get-Items $folder)) { $avail += (Get-NameOf $c) }
  throw ("Path not found: " + $rel + " (missing '" + $name + "', available: " + (($avail | Select-Object -First 12) -join ", ") + ")")
}
function Get-Folder([string]$rel) {
  Find-Root
  $cur = $script:rootFolder
  $acc = $script:rootBase
  if ($rel -ne "") {
    foreach ($part in ($rel -split "/" | Where-Object { $_ -ne "" })) {
      if ($acc -ne "") { $acc = $acc + "/" + $part } else { $acc = $part }
      $cur = Get-SubFolder $cur $part $acc
    }
  }
  return $cur
}
function Split-PathParts([string]$rel) {
  $idx = $rel.LastIndexOf("/")
  if ($idx -lt 0) { return @("", $rel) }
  return @($rel.Substring(0, $idx), $rel.Substring($idx + 1))
}
function Get-ItemByPath([string]$rel) {
  $parts = Split-PathParts $rel
  $folder = Get-Folder $parts[0]
  $leaf = $parts[1]
  for ($t = 0; $t -lt 2; $t++) {
    foreach ($c in (Get-Items $folder)) {
      if ((Get-NameOf $c) -eq $leaf) { return $c }
    }
    Start-Sleep -Milliseconds 250
  }
  throw ("File not found: " + $rel)
}
function Silent-DeleteItem($item) {
  try {
    $pth = ""
    try { $pth = [string]$item.Path } catch {}
    if ($pth -ne "") {
      $hr = [SU.FileOps]::DeleteSilent($pth)
      if ($hr -eq 0) { return $true }
    }
  } catch {}
  return $false
}
function Silent-RenameItem($item, [string]$newName) {
  try {
    $pth = ""
    try { $pth = [string]$item.Path } catch {}
    if ($pth -eq "") { return $false }
    $hr = [SU.FileOps]::RenameSilent($pth, $newName)
    return ($hr -eq 0)
  } catch { return $false }
}
function Silent-Kill($item, [string]$oldName) {
  try { $item.Name = $oldName } catch {}
  Start-Sleep -Milliseconds 120
  try { $null = Silent-DeleteItem $item } catch {}
  return $true
}
function Do-List([string]$rel) {
  $folder = Get-Folder $rel
  $out = @()
  foreach ($c in (Get-Items $folder)) {
    $nm = Get-NameOf $c
    if ($nm -eq "") { continue }
    $isDir = $false; try { $isDir = [bool]$c.IsFolder } catch {}
    $sz = 0
    if (-not $isDir) { $sz = Get-SizeOf $c }
    $out += @{ name = $nm; dir = $isDir; size = $sz }
  }
  return $out
}
function Do-Get([string]$rel, [string]$local) {
  $item = Get-ItemByPath $rel
  [SU.FileOps]::ReadStream($item, $item.Path, $local, (Get-SizeOf $item))
}
function Do-Put([string]$rel, [string]$local) {
  $parts = Split-PathParts $rel
  $folder = Get-Folder $parts[0]
  $leaf = $parts[1]
  $expected = 0
  try { $expected = [int64](Get-Item -LiteralPath $local).Length } catch {}
  $tmpDir = Join-Path $env:TEMP ("switchu_mtp_" + [guid]::NewGuid().ToString("N"))
  New-Item -ItemType Directory -Force -Path $tmpDir | Out-Null
  $tag = [guid]::NewGuid().ToString("N").Substring(0, 8)
  $tmpName = $leaf + ".up" + $tag
  $stagedTmp = Join-Path $tmpDir $tmpName
  $stagedFinal = Join-Path $tmpDir $leaf
  Copy-Item -LiteralPath $local -Destination $stagedTmp -Force
  Copy-Item -LiteralPath $local -Destination $stagedFinal -Force
  try {
    # 1) Copy to a brand-new temporary filename: destination never exists, so
    #    Windows can never show a "copy and replace" confirmation dialog.
    [SU.FileOps]::Upload($stagedTmp, $folder.Self, $folder.Self.Path, $tmpName)
    $uploaded = $false; $lastSz = -1
    for ($t = 0; $t -lt 600 -and -not $uploaded; $t++) {
      Start-Sleep -Milliseconds 150
      if ($t -gt 0 -and ($t % 15) -eq 0) { try { $folder = Get-Folder $parts[0] } catch {} }
      foreach ($c in (Get-Items $folder)) {
        if ((Get-NameOf $c) -eq $tmpName) {
          $lastSz = Get-SizeOf $c
          if ($lastSz -eq $expected) { $uploaded = $true; break }
        }
      }
    }
    if (-not $uploaded) { throw ("Copy to MTP failed for " + $leaf) }
    # 2) Move the old target out of the way (rename is silent; IFileOperation
    #    delete as fallback). Never copy onto an existing filename.
    for ($try = 0; $try -lt 30; $try++) {
      $fr = $null; try { $fr = Get-Folder $parts[0] } catch { $fr = $folder }
      $old = $null
      foreach ($c in (Get-Items $fr)) { if ((Get-NameOf $c) -eq $leaf) { $old = $c; break } }
      if ($null -eq $old) { break }
      if ($try -eq 0) { try { $old.Name = $leaf + ".old" + $tag } catch {} }
      elseif ($try -eq 2) { $null = Silent-Kill $old ($leaf + ".old" + $tag) }
      elseif ($try -eq 5) { $null = Silent-DeleteItem $old }
      elseif ($try -eq 8) { $null = Silent-Kill $old ($leaf + ".old" + [guid]::NewGuid().ToString("N").Substring(0,4)) }
      elseif ($try -eq 12) { $null = Silent-DeleteItem $old }
      Start-Sleep -Milliseconds 200
    }
    $fr = $null; try { $fr = Get-Folder $parts[0] } catch { $fr = $folder }
    foreach ($c in (Get-Items $fr)) {
      if ((Get-NameOf $c) -eq $leaf) { throw ("目标文件无法替换（可能被占用）: " + $leaf) }
    }
    # 3) Rename the uploaded temp file to the real name (silent). If the
    #    device refuses rename, copy from local (target name is now free).
    $renamed = $false
    for ($try = 0; $try -lt 3 -and -not $renamed; $try++) {
      $fr = $null; try { $fr = Get-Folder $parts[0] } catch { $fr = $folder }
      $ti = $null
      foreach ($c in (Get-Items $fr)) { if ((Get-NameOf $c) -eq $tmpName) { $ti = $c; break } }
      if ($null -eq $ti) { break }
      try { $ti.Name = $leaf } catch {}
      Start-Sleep -Milliseconds 200
      $frx = $null; try { $frx = Get-Folder $parts[0] } catch { $frx = $folder }
      $doneRename = $false
      foreach ($c in (Get-Items $frx)) { if ((Get-NameOf $c) -eq $leaf -and (Get-NameOf $c) -ne $tmpName) { $doneRename = $true; break } }
      if (-not $doneRename) { $null = Silent-RenameItem $ti $leaf }
      Start-Sleep -Milliseconds 200
      $fr2 = $null; try { $fr2 = Get-Folder $parts[0] } catch { $fr2 = $folder }
      foreach ($c in (Get-Items $fr2)) { if ((Get-NameOf $c) -eq $leaf) { $renamed = $true; break } }
    }
    if (-not $renamed) {
      $frCheck = $null; try { $frCheck = Get-Folder $parts[0] } catch { $frCheck = $folder }
      foreach ($c in (Get-Items $frCheck)) {
        if ((Get-NameOf $c) -eq $leaf) { throw ("目标文件仍然存在，已取消覆盖以避免弹窗: " + $leaf) }
      }
      [SU.FileOps]::Upload($stagedFinal, $folder.Self, $folder.Self.Path, $leaf)
      $ok = $false
      for ($t = 0; $t -lt 400 -and -not $ok; $t++) {
        Start-Sleep -Milliseconds 150
        if ($t -gt 0 -and ($t % 15) -eq 0) { try { $folder = Get-Folder $parts[0] } catch {} }
        foreach ($c in (Get-Items $folder)) {
          if ((Get-NameOf $c) -eq $leaf) {
            $lastSz = Get-SizeOf $c
            if ($lastSz -eq $expected) { $ok = $true; break }
          }
        }
      }
      if (-not $ok) { throw ("Copy to MTP failed for " + $leaf) }
    }
  } finally {
    Remove-Item -Recurse -Force $tmpDir -ErrorAction SilentlyContinue
  }
}
function Do-Mkdir([string]$rel) {
  $parts = Split-PathParts $rel
  $folder = Get-Folder $parts[0]
  $leaf = $parts[1]
  foreach ($c in (Get-Items $folder)) { if ((Get-NameOf $c) -eq $leaf) { return } }
  try { $null = $folder.NewFolder($leaf) } catch { throw ("MKDIR failed: " + $_.Exception.Message) }
  for ($t = 0; $t -lt 30; $t++) {
    Start-Sleep -Milliseconds 150
    foreach ($c in (Get-Items $folder)) { if ((Get-NameOf $c) -eq $leaf) { return } }
  }
  throw ("MKDIR did not appear: " + $leaf)
}
function Do-Delete([string]$rel) {
  $parts = Split-PathParts $rel
  $folder = Get-Folder $parts[0]
  $leaf = $parts[1]
  for ($t = 0; $t -lt 20; $t++) {
    $target = $null
    foreach ($c in (Get-Items $folder)) { if ((Get-NameOf $c) -eq $leaf) { $target = $c; break } }
    if ($null -eq $target) { return }
    if ($t -eq 0) { $null = Silent-DeleteItem $target }
    elseif ($t -eq 3) { try { $target.Name = $leaf + ".old" } catch {} }
    Start-Sleep -Milliseconds 150
  }
}
function Rename-Art([string]$rel,[string]$leaf) {
  $parts = Split-PathParts $rel
  if ($leaf -notmatch '^[a-zA-Z0-9_-][a-zA-Z0-9._-]+$' -or $leaf.Contains('..')) { throw 'Invalid file name' }
  $folder = Get-Folder $parts[0]
  foreach ($item in (Get-Items $folder)) { if ((Get-NameOf $item) -eq $leaf) { throw 'File already exists' } }
  $target = Get-ItemByPath $rel
  if (-not (Silent-RenameItem $target $leaf)) { try { $target.Name = $leaf } catch {} }
  for ($i=0; $i -lt 15; $i++) {
    Start-Sleep -Milliseconds 180
    $names = @(foreach ($entry in (Get-Items (Get-Folder $parts[0]))) { Get-NameOf $entry })
    if (($names -contains $leaf) -and ($names -notcontains $parts[1])) { return }
  }
  throw 'USB rename unavailable. Use the built-in FTP service.'
}
function Remove-ArtBackup([string]$rel) {
  if (!$rel.EndsWith('.su-bak')) { throw 'Invalid backup' }
  $parts = Split-PathParts $rel
  $target = Get-ItemByPath $rel
  $null = Silent-DeleteItem $target
  for ($i=0; $i -lt 15; $i++) {
    Start-Sleep -Milliseconds 180
    $names = @(foreach ($entry in (Get-Items (Get-Folder $parts[0]))) { Get-NameOf $entry })
    if ($names -notcontains $parts[1]) { return }
  }
  throw 'USB backup retained. Check the device.'
}
function Do-Devices {
  $out = @()
  $pc = $script:sh.NameSpace(17)
  foreach ($it in @($pc.Items())) {
    $nm = Get-NameOf $it
    $tp = ""; try { $tp = [string]$it.Type } catch {}
    $pth = ""; try { $pth = [string]$it.Path } catch {}
    $isFs = $false; try { $isFs = [bool]$it.IsFileSystem } catch {}
    $out += @{ name = $nm; type = $tp; path = $pth; fs = $isFs }
  }
  return $out
}

while ($true) {
  $line = [Console]::In.ReadLine()
  if ($null -eq $line) { break }
  if ($line.Trim() -eq "") { continue }
  $parts = $line -split "\|"
  if ($parts.Length -lt 4) { continue }
  $rid = $parts[0]
  $action = Dec $parts[1]
  $path = Dec $parts[2]
  $local = Dec $parts[3]
  $out = $null
  try {
    switch ($action) {
      "ping" { $out = @{ pong = $true } }
      "reset" { $script:rootFolder = $null; $script:rootItem = $null; $script:rootBase = ""; $out = @{ ok = $true } }
      "renameArt" { Rename-Art $path $local; $out = @{ ok = $true } }
      "removeBackup" { Remove-ArtBackup $path; $out = @{ ok = $true } }
      "devices" { $out = Do-Devices }
      "list" { $out = Do-List $path }
      "get" { Do-Get $path $local; $out = @{ ok = $true } }
      "put" { Do-Put $path $local; $out = @{ ok = $true } }
      "mkdir" { Do-Mkdir $path; $out = @{ ok = $true } }
      "delete" { Do-Delete $path; $out = @{ ok = $true } }
      default { throw ("Unknown action: " + $action) }
    }
    SendResp $rid $true $out ""
  } catch {
    SendResp $rid $false $null ([string]$_.Exception.Message)
  }
}
'''


def ensure_worker_script():
    # Write the worker atomically/versioned. The old code encoded as ASCII and
    # silently failed once the script contained Chinese strings, leaving a
    # stale worker in %TEMP% (with the old CopyHere replace dialog behavior).
    try:
        data = PS_WORKER.encode("utf-8-sig")
    except Exception:
        data = PS_WORKER.encode("utf-8")
    tag = hashlib.sha1(data).hexdigest()[:12]
    p = os.path.join(tempfile.gettempdir(), "switchu_mtp_worker_%s.ps1" % tag)
    try:
        if not os.path.isfile(p) or os.path.getsize(p) != len(data):
            tmp = p + ".tmp"
            with open(tmp, "wb") as f:
                f.write(data)
            try:
                os.replace(tmp, p)
            except Exception:
                if not os.path.isfile(p):
                    with open(p, "wb") as f:
                        f.write(data)
                try:
                    os.remove(tmp)
                except Exception:
                    pass
    except Exception:
        try:
            with open(p, "wb") as f:
                f.write(data)
        except Exception:
            pass
    return p


class Mtp:
    """Persistent PowerShell MTP bridge (serialized requests)."""
    def __init__(self, dev=""):
        self.dev = dev
        self.last_err = ""
        self.alive = False
        self.proc = None
        self.errbuf = []
        self.seq = 0
        self.lock = threading.Lock()
        self._start()

    def _start(self):
        script = ensure_worker_script()
        enc = base64.b64encode(self.dev.encode("utf-8")).decode("ascii")
        flags = 0x08000000 if os.name == "nt" else 0
        self.proc = subprocess.Popen(
            ["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", script, "-DevB64", enc],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            creationflags=flags)
        self.qq = queue.Queue()
        self.errbuf = []
        proc = self.proc

        def rd():
            try:
                for ln in iter(proc.stdout.readline, b""):
                    self.qq.put(ln.decode("utf-8", "replace").strip())
            except Exception:
                pass
            self.qq.put(None)

        def rde():
            try:
                self.errbuf.append(proc.stderr.read().decode("utf-8", "replace"))
            except Exception:
                pass

        threading.Thread(target=rd, daemon=True).start()
        threading.Thread(target=rde, daemon=True).start()
        self.seq = 0
        self.alive = True
        try:
            self._call("ping", timeout=20)
        except Exception as e:
            self.close()
            self.last_err = str(e)
            raise

    def _ensure(self):
        # Only a user reconnect can start a new session. Queued thumbnail jobs
        # must never revive a disconnected bridge or replay an uncertain write.
        return self.alive and self.proc is not None and self.proc.poll() is None

    def close(self):
        self.alive = False
        try:
            self.proc.stdin.close()
        except Exception:
            pass
        try:
            self.proc.kill()
        except Exception:
            pass

    def _call(self, action, path="", local="", timeout=120):
        with self.lock:
            if not self.alive or self.proc is None or self.proc.poll() is not None:
                self.alive = False
                err = "".join(self.errbuf).strip()[:300]
                raise RuntimeError("MTP 后台进程已退出" + ("：" + err if err else "，请重新点击连接"))
            self.seq += 1
            rid = str(self.seq)
            e = lambda x: base64.b64encode(x.encode("utf-8")).decode("ascii")
            line = "%s|%s|%s|%s\n" % (rid, e(action), e(path), e(local))
            try:
                self.proc.stdin.write(line.encode("ascii"))
                self.proc.stdin.flush()
            except Exception as ex:
                self.alive = False
                raise RuntimeError("MTP 写入失败: " + str(ex))
            deadline = time.monotonic() + timeout
            while True:
                try:
                    ln = self.qq.get(timeout=max(0, deadline - time.monotonic()))
                except queue.Empty:
                    self.close()
                    self.last_err = "USB 操作超时，请检查连接并重新连接主机（%s）" % action
                    raise TimeoutError(self.last_err) from None
                if ln is None:
                    self.alive = False
                    time.sleep(0.1)
                    err = "".join(self.errbuf).strip()[:300]
                    raise RuntimeError("MTP 后台进程已退出" + ("：" + err if err else "，请重新点击连接"))
                if not ln.startswith(rid + "|"):
                    continue
                try:
                    o = json.loads(base64.b64decode(ln.split("|", 1)[1]).decode("utf-8", "replace"))
                except Exception:
                    raise RuntimeError("MTP 响应解析失败")
                if not o.get("ok"):
                    raise RuntimeError(str(o.get("err") or "MTP 操作失败"))
                return o.get("data")

    def ls_recursive(self, p):
        # The Shell MTP bridge only lists one directory at a time. Signal the
        # incremental scanner, which can update rows while scanning continues.
        return None

    def read_thumb(self, p, size=160):
        # MTP has no THUMB command. The preview worker downsamples locally.
        return self.read(p)

    def move_art(self,src,dst):
        if os.path.dirname(src)!=os.path.dirname(dst): raise ValueError(dst)
        self._call('renameArt',src,os.path.basename(dst),timeout=60)

    def replace_art(self,path,old,new):
        # Stage the upload separately. Never use the normal overwrite path for originals.
        tmp,backup=path+'.su-tmp',path+'.su-bak'
        self.write(tmp,new)
        if self.read(tmp)!=new or self.read(path)!=old:
            raise IOError('USB 传输校验失败，已保留原图')
        self.move_art(path,backup)
        try:
            self.move_art(tmp,path)
        except Exception:
            # The bridge refuses to rename onto an existing file, even after an uncertain reply.
            self.move_art(backup,path)
            raise
        if self.read(path)!=new:
            raise IOError('USB 写入未确认，已保留备份：'+backup)
        self._call('removeBackup',backup,timeout=60)

    def devices(self):
        try:
            return self._call("devices", timeout=30) or []
        except Exception:
            return []

    def ls(self, p):
        if not self._ensure():
            return None
        try:
            d = self._call("list", p, timeout=20)
            if d is None:
                return []
            if isinstance(d, dict):
                d = [d]
            return d
        except Exception as e:
            self.last_err = str(e)
            return None

    def read(self, p):
        if not self._ensure():
            return None
        tmp = None
        try:
            fd, tmp = tempfile.mkstemp(prefix="sumtp_")
            os.close(fd)
            os.remove(tmp)
            self._call("get", p, tmp, timeout=20)
            with open(tmp, "rb") as f:
                return f.read()
        except Exception as e:
            self.last_err = str(e)
            return None
        finally:
            if tmp:
                try:
                    os.remove(tmp)
                except Exception:
                    pass

    def write(self, p, data):
        if not self._ensure():
            raise RuntimeError(self.last_err or "MTP 未连接")
        fd, tmp = tempfile.mkstemp(prefix="sumtp_")
        os.close(fd)
        with open(tmp, "wb") as f:
            f.write(data)
        try:
            self._call("put", p, tmp, timeout=90)
        except Exception as e:
            self.last_err = str(e)
            raise
        finally:
            try:
                os.remove(tmp)
            except Exception:
                pass

    def mkdir(self, p):
        if not self._ensure():
            return False
        try:
            self._call("mkdir", p, timeout=90)
            return True
        except Exception as e:
            self.last_err = str(e)
            return False

    def delete(self, p):
        if not self._ensure():
            return False
        try:
            self._call("delete", p, timeout=90)
            return True
        except Exception as e:
            self.last_err = str(e)
            return False


class Ftp:
    def __init__(self, host, port=5000, user="anonymous", pw=""):
        self.host = host.strip()
        self.port = int(port or 5000)
        self.user = user or "anonymous"
        self.pw = pw or ""
        self.last_err = ""
        self.root = ""
        self.lock = threading.Lock()
        self.closed = False
        self._ka_stop = threading.Event()
        self._connect()
        self._ka_thread = threading.Thread(target=self._keepalive_loop, daemon=True)
        self._ka_thread.start()

    def _connect(self):
        old = getattr(self, "f", None)
        if old is not None:
            try:
                old.close()
            except Exception:
                pass
        self.f = ftplib.FTP()
        self.f.connect(self.host, self.port, timeout=60)
        try:
            self.f.sock.settimeout(60)
            self.f.sock.setsockopt(socket.SOL_SOCKET, socket.SO_KEEPALIVE, 1)
            self.f.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        except Exception:
            pass
        try:
            self.f.login(self.user, self.pw)
        except Exception:
            self.f.login()
        self.root = ""
        for cand in ("", "/sdmc:", "/sdmc"):
            try:
                names = {n.rstrip("/").split("/")[-1] for n in self.f.nlst(cand or ".")}
                if "config" in names or "switch" in names:
                    self.root = cand.rstrip("/")
                    break
            except Exception:
                pass

    def _reconnect_retry(self):
        last = None
        for i in range(3):
            try:
                self._connect()
                return
            except Exception as e:
                last = e
                try:
                    time.sleep(0.35 * (i + 1))
                except Exception:
                    pass
        if last is not None:
            raise last

    def _keepalive_loop(self):
        # RemoteServer closes idle control sessions; NOOP keeps this link alive
        # and transparently reconnects after a Wi-Fi/Switch hiccup.
        while not self._ka_stop.wait(18.0):
            if self.closed:
                return
            if not self.lock.acquire(timeout=1.0):
                continue
            try:
                if self.closed:
                    return
                try:
                    self.f.voidcmd("NOOP")
                except Exception:
                    try:
                        self._reconnect_retry()
                    except Exception as e:
                        self.last_err = str(e)
            finally:
                self.lock.release()

    def close(self):
        self.closed = True
        self._ka_stop.set()
        try:
            if self.lock.acquire(timeout=2.0):
                try:
                    try:
                        self.f.quit()
                    except Exception:
                        try:
                            self.f.close()
                        except Exception:
                            pass
                finally:
                    self.lock.release()
        except Exception:
            pass

    def _p(self, p):
        return (self.root + "/" + p.lstrip("/")) if self.root else "/" + p.lstrip("/")

    def verify_support(self):
        with self.lock:
            try:
                if self.f.sendcmd('SUFILE')=='200 SUFILE 1': return
            except ftplib.error_perm:
                pass
        raise IOError('请先更新 SwitchU，使用内置 FTP 连接后再优化')

    def art_head(self,path):
        with self.lock:
            code,size,head=self.f.sendcmd('SUHEAD '+self._p(path)).split()
            if code!='213': raise IOError('无法读取文件头')
            return int(size),bytes.fromhex(head)

    def replace_art(self,path,old,new):
        command='SUPUT %d %d %d %d %s'%(len(old),zlib.crc32(old),len(new),zlib.crc32(new),self._p(path))
        with self.lock:
            # Never retry an ambiguous commit: re-scan and compare first.
            if not self.f.storbinary(command,io.BytesIO(new),blocksize=65536).startswith('226'):
                raise IOError('主机未确认写入，请重新连接')

    def ls_recursive(self, p):
        """Single-roundtrip recursive LIST (falls back to None on old servers)."""
        if getattr(self, "_ls_recursive_unsupported", False):
            return None
        with self.lock:
            def go():
                lines = []
                self.f.retrlines("LIST -R " + self._p(p), lines.append)
                out = []
                for ln in lines:
                    parts = ln.split(None, 8)
                    if len(parts) < 9:
                        continue
                    name = parts[8].strip()
                    if not name or name in (".", ".."):
                        continue
                    isdir = parts[0].startswith("d")
                    try:
                        sz = 0 if isdir else int(parts[4])
                    except Exception:
                        sz = 0
                    out.append({"name": name, "dir": isdir, "size": sz})
                return out
            try:
                return self._retry(go)
            except Exception as e:
                self.last_err = str(e)
                self._ls_recursive_unsupported = True
                return None

    def read_thumb(self, p, size=160):
        """Server-side JPEG thumbnail; falls back to full RETR for old servers."""
        if getattr(self, "thumb_ok", True):
            with self.lock:
                def go():
                    buf = bytearray()
                    self.f.retrbinary("THUMB %d %s" % (int(size), self._p(p)), buf.extend)
                    return bytes(buf)
                try:
                    return self._retry(go)
                except Exception as e:
                    msg = str(e)
                    if msg.startswith("500") or msg.startswith("502") or msg.startswith("504"):
                        self.thumb_ok = False
                    elif msg.startswith("550") and "thumb failed" not in msg.lower():
                        return None
                    else:
                        self.last_err = msg
        return self.read(p)

    def _retry(self, fn):
        try:
            return fn()
        except Exception as e:
            self.last_err = str(e)
            if isinstance(e, ftplib.error_perm) and str(e).startswith(("550", "553", "501")):
                raise
            try:
                self._reconnect_retry()
            except Exception as e2:
                self.last_err = str(e2)
                raise
            try:
                return fn()
            except Exception as e3:
                self.last_err = str(e3)
                try:
                    self._reconnect_retry()
                except Exception:
                    raise e3
                return fn()

    def ls(self, p):
        with self.lock:
            def go():
                lines = []
                self.f.retrlines("LIST " + self._p(p), lines.append)
                out = []
                for ln in lines:
                    parts = ln.split(None, 8)
                    if len(parts) < 9:
                        continue
                    name = parts[8].strip()
                    if not name or name in (".", ".."):
                        continue
                    isdir = parts[0].startswith("d")
                    try:
                        sz = 0 if isdir else int(parts[4])
                    except Exception:
                        sz = 0
                    out.append({"name": name, "dir": isdir, "size": sz})
                return out
            try:
                return self._retry(go)
            except Exception:
                return None

    def read(self, p):
        with self.lock:
            def go():
                buf = bytearray()
                self.f.retrbinary("RETR " + self._p(p), buf.extend)
                return bytes(buf)
            try:
                return self._retry(go)
            except Exception:
                return None

    def write(self, p, data):
        with self.lock:
            def go():
                d = os.path.dirname(p)
                cur = ""
                if d:
                    for part in d.split("/"):
                        cur += "/" + part
                        try:
                            self.f.mkd(self._p(cur.lstrip("/")))
                        except Exception:
                            pass
                self.f.storbinary("STOR " + self._p(p), io.BytesIO(data))
            self._retry(go)

    def mkdir(self, p):
        with self.lock:
            def go():
                cur = ""
                for part in p.split("/"):
                    cur += ("/" if cur else "") + part
                    try:
                        self.f.mkd(self._p(cur))
                    except Exception:
                        pass
            try:
                self._retry(go)
            except Exception:
                pass

    def delete(self, p):
        with self.lock:
            def go():
                self.f.delete(self._p(p))
            try:
                self._retry(go)
            except Exception:
                pass


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------
def parse_page_order(layout_data, settings_data, folders_data):
    """Return ({tid: (page_number, order_index)}, total_placed) from SwitchU layout."""
    try:
        layout = json.loads(layout_data.decode("utf-8", "replace")) if layout_data else {}
    except Exception:
        layout = {}
    try:
        settings = json.loads(settings_data.decode("utf-8", "replace")) if settings_data else {}
    except Exception:
        settings = {}
    try:
        folders_j = json.loads(folders_data.decode("utf-8", "replace")) if folders_data else {}
    except Exception:
        folders_j = {}
    cols = max(1, min(8, int(settings.get("gridColumns", 5) or 5)))
    rows = max(1, min(5, int(settings.get("gridRows", 3) or 3)))
    per_page = cols * rows
    folders = {}
    for f in (folders_j.get("folders") or []):
        if not isinstance(f, dict):
            continue
        fid = f.get("id", 0)
        titles = [str(t).upper() for t in (f.get("titles") or []) if t]
        folders[str(fid)] = titles
    slots = layout.get("slots") or []
    out = {}
    pos = 0
    for idx, tok in enumerate(slots):
        if tok in (None, "", 0, "0"):
            continue
        tid = str(tok).upper()
        page = idx // per_page + 1
        if tid.startswith("F1000000"):
            try:
                fid = str(int(tid, 16) & 0xFFFFFFFF)
            except Exception:
                continue
            for t in folders.get(fid, []):
                if len(t) == 16 and t not in out:
                    out[t] = (page, pos)
                    pos += 1
        elif len(tid) == 16:
            if tid not in out:
                out[tid] = (page, pos)
                pos += 1
    return out


def parse_apps(data):
    out = []
    if not data or len(data) < 4:
        return out
    n = int.from_bytes(data[:4], "little")
    o = 4
    for _ in range(min(n, 2000)):
        if o + 24 > len(data):
            break
        tid = int.from_bytes(data[o:o + 8], "little")
        nl = int.from_bytes(data[o + 8:o + 12], "little")
        il = int.from_bytes(data[o + 12:o + 16], "little")
        known = data[o + 22]
        o += 24
        if o + nl > len(data):
            break
        name = data[o:o + nl].split(b"\0")[0].decode("utf-8", "replace").strip()
        o += nl + (0 if known else 8) + il
        if tid and name:
            out.append(("%016X" % tid, name))
    return sorted(out, key=lambda x: x[1].lower())


def getjson(url, key):
    r = urllib.request.Request(url, headers={"Authorization": "Bearer " + key, "Accept": "application/json", "User-Agent": "SwitchU-PC/5"})
    with urllib.request.urlopen(r, timeout=30) as f:
        return json.loads(f.read().decode("utf-8", "replace"))


def is_dmca_placeholder(im):
    """SteamGridDB serves a black image with pink 'This asset has been removed...'
    text for DMCA-removed assets. Detect that signature so it can be hidden."""
    try:
        small = im.convert("RGB").resize((96, 96))
        px = list(small.getdata())
        n = len(px)
        if n == 0:
            return False
        dark = 0
        colored = 0
        pink = 0
        for r, g, b in px:
            mx = max(r, g, b)
            if mx < 45:
                dark += 1
            else:
                colored += 1
                if r > 90 and b > 40 and g < r * 0.7:
                    pink += 1
        return (dark * 100 / n > 75 and colored > 0 and colored * 100 / n < 35
                and pink * 100 / max(1, colored) > 55)
    except Exception:
        return False


def getbytes(url, t=120):
    r = urllib.request.Request(url, headers={"User-Agent": "SwitchU-PC/5"})
    with urllib.request.urlopen(r, timeout=t) as f:
        return f.read()


_tls_local = threading.local()


def _getjson_plain(url, timeout=8):
    """Anonymous JSON GET (no SteamGridDB key) with short timeout."""
    r = urllib.request.Request(url, headers={"Accept": "application/json", "User-Agent": "SwitchU-PC/5"})
    with urllib.request.urlopen(r, timeout=timeout) as f:
        return json.loads(f.read().decode("utf-8", "replace"))


def is_pure_english_name(name):
    """True for a usable English/Latin game title (rejects CJK/kana/hangul etc.)."""
    s = (name or "").strip()
    if not s:
        return False
    if re.fullmatch(r"[0-9A-Fa-f]{16}", s):
        return False  # title-id fallback placeholder, not a game name
    has_letter = False
    for ch in s:
        if ch.isascii():
            if ch.isalpha():
                has_letter = True
            continue
        if ch.isalpha():
            try:
                if not unicodedata.name(ch).startswith("LATIN"):
                    return False
            except Exception:
                return False
            has_letter = True
            continue
        if ch in "’‘“”–—・·":
            continue
        return False
    return has_letter


def _steam_store_english_name(term):
    u = "https://store.steampowered.com/api/storesearch/?term=%s&l=english&cc=US" % urllib.parse.quote(term)
    j = _getjson_plain(u, 8)
    for it in j.get("items") or []:
        nm = (it.get("name") or "").strip()
        if is_pure_english_name(nm):
            return nm
    return ""


def _sgdb_autocomplete_english_name(term, key):
    if not key:
        return ""
    j = getjson(API + "/search/autocomplete/" + urllib.parse.quote(term), key)
    for g in j.get("data") or []:
        nm = (g.get("name") or "").strip()
        if is_pure_english_name(nm):
            return nm
    return ""


def _mymemory_english(term):
    u = "https://api.mymemory.translated.net/get?q=%s&langpair=auto|en" % urllib.parse.quote(term)
    j = _getjson_plain(u, 8)
    txt = ((j.get("responseData") or {}).get("translatedText") or "").strip()
    txt = html.unescape(txt)
    return txt if is_pure_english_name(txt) else ""


def resolve_official_english_name(title, en, key=""):
    """Find the official English title online when local NACP English is missing/localized."""
    terms = []
    for t in (title, en):
        t = (t or "").strip()
        if t and t not in terms and not re.fullmatch(r"[0-9A-Fa-f]{16}", t):
            terms.append(t)
    for t in terms:
        if is_pure_english_name(t):
            return t
    for t in terms:
        for fn in (lambda q: _steam_store_english_name(q),
                   lambda q: _sgdb_autocomplete_english_name(q, key)):
            try:
                nm = fn(t)
                if nm:
                    return nm
            except Exception:
                pass
    for t in terms:
        try:
            tr = _mymemory_english(t)
        except Exception:
            tr = ""
        if tr:
            for fn in (lambda q: _steam_store_english_name(q),
                       lambda q: _sgdb_autocomplete_english_name(q, key)):
                try:
                    nm = fn(tr)
                    if nm:
                        return nm
                except Exception:
                    pass
            return tr
    return (en or title or "").strip()


def _meta_dir(tid):
    return "config/SwitchU/steamgriddb/" + tid


def read_saved_search_query(m, tid):
    if m is None or not tid:
        return ""
    try:
        b = m.read(_meta_dir(tid) + "/metadata.json")
        if not b:
            return ""
        j = json.loads(b.decode("utf-8", "replace"))
        if not isinstance(j, dict):
            return ""
        q = j.get("searchQuery")
        q = q.strip() if isinstance(q, str) else ""
        if not q:
            return ""
        manual = bool(j.get("searchQueryManual") or j.get("manualSearchQuery"))
        return q if (manual or is_pure_english_name(q)) else ""
    except Exception:
        return ""


def save_search_query(m, tid, query):
    """Persist a manual search query so the next selection auto-searches with it."""
    q = (query or "").strip()
    if m is None or not tid or tid == "GLOBAL" or not q:
        return False
    try:
        d = _meta_dir(tid)
        with _META_LOCK:
            raw = m.read(d + "/metadata.json")
            meta = {}
            if raw:
                try:
                    meta = json.loads(raw.decode("utf-8", "replace"))
                except Exception:
                    meta = {}
            if not isinstance(meta, dict):
                meta = {}
            try:
                meta.setdefault("titleId", int(tid, 16))
            except Exception:
                pass
            meta["searchQuery"] = q
            meta["searchQueryManual"] = True
            try:
                m.write(d + "/metadata.json", json.dumps(meta, indent=2).encode("utf-8"))
            except Exception:
                m.mkdir(d)
                m.write(d + "/metadata.json", json.dumps(meta, indent=2).encode("utf-8"))
        return True
    except Exception:
        return False


def getbytes_fast(url, t=30):
    """Keep-alive HTTPS GET per worker thread: avoids a TLS handshake per thumbnail."""
    u = urllib.parse.urlsplit(url)
    key = (u.scheme, u.netloc)
    conn = getattr(_tls_local, "conn", None)
    if conn is None or getattr(_tls_local, "key", None) != key:
        if conn is not None:
            try:
                conn.close()
            except Exception:
                pass
        if u.scheme == "https":
            conn = http.client.HTTPSConnection(u.netloc, timeout=t, context=ssl.create_default_context())
        else:
            conn = http.client.HTTPConnection(u.netloc, timeout=t)
        _tls_local.conn = conn
        _tls_local.key = key
    path = u.path + (("?" + u.query) if u.query else "")
    last = None
    for attempt in range(2):
        try:
            conn.request("GET", path, headers={"User-Agent": "SwitchU-PC/5", "Accept": "image/*", "Connection": "keep-alive"})
            resp = conn.getresponse()
            data = resp.read()
            if resp.status < 200 or resp.status >= 300:
                raise Exception("HTTP %d" % resp.status)
            return data
        except Exception as e:
            last = e
            try:
                conn.close()
            except Exception:
                pass
            _tls_local.conn = None
            if u.scheme == "https":
                conn = http.client.HTTPSConnection(u.netloc, timeout=t, context=ssl.create_default_context())
            else:
                conn = http.client.HTTPConnection(u.netloc, timeout=t)
            _tls_local.conn = conn
            _tls_local.key = key
    raise last


def span_family(cols, rows):
    if (cols, rows) in WIDE_SPANS:
        return "wide"
    if (cols, rows) in TALL_SPANS:
        return "tall"
    return "square"


def custom_file_name(cols, rows):
    if span_family(cols, rows) == "square":
        return "gridsquare.img"
    return "slot_%dx%d.img" % (cols, rows)


def local_thumb_path(tid, kind, fn):
    safe = fn.replace(".", "_")
    return os.path.join(THUMB_DIR, "v80_%s_%s_%s.png" % (tid, kind, safe))


def parse_layout_sizes(data):
    out = {}
    try:
        j = json.loads(data.decode("utf-8", "replace")) if data else {}
        for it in j.get("gameSizes", []) or []:
            if not isinstance(it, dict):
                continue
            tid = str(it.get("titleId", "")).upper().zfill(16)
            if len(tid) == 16 and all(c in "0123456789ABCDEF" for c in tid):
                out[tid] = (int(it.get("columns", 1) or 1), int(it.get("rows", 1) or 1))
    except Exception:
        pass
    return out


_CACHE = struct.Struct('<IIIIQQQ')
_PNG = b'\x89PNG\r\n\x1a\n'


def compact_cache(data, old_size, new_size):
    """Keep the cache stamp and dimensions. Drop only a constant 255 alpha plane."""
    if len(data) < _CACHE.size:
        return data
    magic, version, w, h, source, stamp, count = _CACHE.unpack_from(data)
    if (magic != 0x43415553 or version not in (1,2) or not 0 < w*h <= 3840*2160
            or source != old_size or count != len(data)-40 or count != w*h*(5-version)):
        return data
    if version == 1 and data[43::4].count(255) == w*h:
        result = bytearray(40+3*w*h)
        _CACHE.pack_into(result,0,magic,2,w,h,new_size,stamp,3*w*h)
        for channel in range(3):
            result[40+channel::3] = data[40+channel::4]
        return bytes(result)
    if source == new_size:
        return data
    return data[:16]+struct.pack('<Q', new_size)+data[24:]


def artwork_files(m, connected):
    root = 'config/SwitchU/'
    art = root+'steamgriddb/'
    files = {}
    def add(directory, entry, theme=False):
        name = entry['name']
        if entry['dir'] or '..' in name:
            return
        backup = name.endswith('.su-bak')
        if backup:
            name = name[:-7]
        pattern = (r'(?:home|lock)_(?:land|port)(?:\.orig)?\.png' if theme else
                   r'[A-Za-z0-9_-][A-Za-z0-9_.-]*\.(?:png|img|img\.[A-Za-z0-9_.-]+\.rgba-cache)')
        if not re.fullmatch(pattern,name):
            return
        path = directory+name
        if path in files:
            raise IOError('原文件和备份同时存在，请先核对 '+path)
        files[path] = (int(entry.get('size') or 0),backup)
    if isinstance(m, Ftp):
        entries=m.ls_recursive(art.rstrip('/'))
        if entries is None:
            raise IOError('无法读取游戏图片目录')
        for e in entries:
            tid,_,name=e['name'].partition('/')
            if re.fullmatch('[A-Fa-f0-9]{16}',tid):
                add(art+tid+'/',dict(e,name=name))
        themes=m.ls(root+'customize')
    else:
        roots=m.ls(root.rstrip('/'))
        if roots is None:
            raise IOError('无法读取 SwitchU 目录')
        folders={e['name'] for e in roots if e['dir']}
        titles=m.ls(art.rstrip('/')) if 'steamgriddb' in folders else []
        if titles is None:
            raise IOError('无法读取游戏图片目录')
        for e in titles:
            if not connected(): break
            if e['dir'] and re.fullmatch('[a-fA-F0-9]{16}',e['name']):
                directory=art+e['name']
                entries=m.ls(directory)
                if entries is None: raise IOError('无法读取 '+directory)
                for item in entries: add(directory+'/',item)
        themes=m.ls(root+'customize') if 'customize' in folders else []
    if themes is None: raise IOError('无法读取壁纸目录')
    for entry in themes: add(root+'customize/',entry,True)
    return files


def optimize_existing(m, progress, connected):
    ftp=isinstance(m,Ftp)
    if ftp: m.verify_support()
    files=artwork_files(m,connected)
    stamps={}
    saved=done=changed=0
    def summary():
        return '已压缩 %d 个，节省 %.2f MiB' % (changed,saved/1048576)
    progress(0,len(files),summary())
    for path in sorted(files,key=lambda p:p.endswith('.rgba-cache')):
        if not connected(): break
        size,backup=files[path]
        cached=path.endswith('.rgba-cache')
        if ftp:
            size,header=m.art_head(path)
        else:
            if backup: m.move_art(path+'.su-bak',path)
            header=None
        limit=(16 if cached else 12)<<20
        if not cached: stamps[path]=(size,size)
        stamp=stamps.get(path.rpartition('.img.')[0]+'.img') if cached else None
        eligible=0<size<=limit
        if cached:
            eligible=eligible and stamp and (header is None or
                (header[:4]==b'SUAC' and (header[4:8]!=b'\x02\0\0\0' or stamp[0]!=stamp[1])))
        else:
            eligible=eligible and (header is None or header.startswith(_PNG))
        if eligible:
            raw=m.read(path)
            if not raw or len(raw)!=size or (header is not None and not raw.startswith(header)):
                raise IOError('文件已变动或读取中断，已停止：'+path)
            result=compact_cache(raw,*stamp) if cached else compact_png(raw)
            if result!=raw and len(result)<=size and connected():
                m.replace_art(path,raw,result)
                if not cached: stamps[path]=(size,len(result))
                if len(result)<size:
                    changed+=1
                    saved+=size-len(result)
            del raw,result
        done+=1
        progress(done,len(files),summary())
    return ('优化完成' if done==len(files) and connected() else '已停止')+' · 已检查 %d 个文件\n'%done+summary()


def _png_idat(packed):
    chunk = b'IDAT' + packed
    return struct.pack('>I', len(packed)) + chunk + struct.pack('>I', zlib.crc32(chunk))


def _refilter_png(data, raw, packed, thorough):
    # Only direct, 8-bit samples. Never convert palettes, interlacing or 16-bit data.
    w, h, depth, color, cm, fm, interlace = struct.unpack_from('>IIBBBBB', data, 16)
    channels = {0: 1, 2: 3, 4: 2, 6: 4}.get(color)
    if (not channels or depth != 8 or cm or fm or interlace or not 0 < w <= 16384
            or not 0 < h <= 16384 or (1 + w * channels) * h != len(raw)):
        return packed
    # Decode only the bounded raster, without processing embedded metadata.
    with Image.open(io.BytesIO(data[:33] + _png_idat(packed) + data[-12:])) as im:
        im.load()
        # Only transplant IDAT payloads. Keep the original profile, tRNS and text.
        im.info.clear()
        chunks = PngImagePlugin.getchunks(im, optimize=True, compress_type=zlib.Z_FILTERED)
        if chunks[0][:2] != (b'IHDR', data[16:29]):
            return packed
        filtered = b''.join(part for kind, part, _ in chunks if kind == b'IDAT')
        candidate = filtered
        if thorough:
            rows = zlib.decompress(filtered)
            if rows != raw:
                candidate = min(filtered, zlib.compress(rows, 9), key=len)
        if len(candidate) < len(packed):
            with Image.open(io.BytesIO(data[:33] + _png_idat(candidate) + data[-12:])) as check:
                if check.mode == im.mode and check.size == im.size and check.tobytes() == im.tobytes():
                    return candidate
    return packed


def compact_png(data, *, thorough=True):
    """Choose the smallest lossless PNG encoding, preserving all non-image chunks."""
    if not data.startswith(b'\x89PNG\r\n\x1a\n') or len(data) > 12 << 20:
        return data
    first = end = None
    parts = []
    i = 8
    try:
        while i + 12 <= len(data):
            n, kind = struct.unpack_from('>I4s', data, i)
            after = i + n + 12
            if after > len(data) or kind == b'acTL':
                return data
            if zlib.crc32(data[i+4:after-4]) != struct.unpack_from('>I', data, after-4)[0]:
                return data
            if kind == b'IEND' and after != len(data):
                return data
            if kind == b'IDAT':
                if end is not None and i != end:
                    return data
                first, end = first or i, after
                parts.append(data[i+8:after-4])
            i = after
        if (not parts or i != len(data) or kind != b'IEND' or n
                or data[8:16] != struct.pack('>I4s', 13, b'IHDR')):
            return data
        decoder = zlib.decompressobj()
        raw = decoder.decompress(b''.join(parts), 36 << 20)
        if not decoder.eof or decoder.unused_data:
            return data
        packed = _refilter_png(data, raw, zlib.compress(raw, 9), thorough)
        if len(packed) + 12 >= end - first:
            return data
        return data[:first] + _png_idat(packed) + data[end:]
    except (struct.error, zlib.error, MemoryError, OSError, ValueError, SyntaxError, IndexError):
        return data


def apply_art(m, tid, title, kind, url=None, raw=None, gid=0, gname="", cid=0, query="", cols=1, rows=1):
    if kind in THEME_FILES or kind in ("wallpaper", "lockscreen"):
        data = raw if raw is not None else getbytes(url, 180)
        if not data:
            raise Exception("下载失败")
        im = Image.open(io.BytesIO(data)).convert("RGB")
        iw, ih = im.size
        def cover_crop(tw, th):
            src_a = iw / max(1, ih); dst_a = tw / th
            if src_a > dst_a:
                nw = int(ih * dst_a); x = (iw - nw) // 2; c = im.crop((x, 0, x + nw, ih))
            else:
                nh = int(iw / dst_a); y = (ih - nh) // 2; c = im.crop((0, y, iw, y + nh))
            return c.resize((tw, th), Image.LANCZOS)
        if kind in THEME_FILES:
            tw, th = THEME_FILES[kind]
            slots = [(kind, tw, th)]
        else:
            slots = [("home_land", 1280, 720), ("home_port", 720, 1280)] if kind == "wallpaper" else [("lock_land", 1280, 720), ("lock_port", 720, 1280)]
        base_dir = "config/SwitchU/customize"
        meta_raw = None
        try:
            meta_raw = m.read(base_dir + "/wallpaper.json")
        except Exception:
            pass
        for key, tw, th in slots:
            buf = io.BytesIO(); cover_crop(tw, th).save(buf, "PNG"); png = compact_png(buf.getvalue(), thorough=False)
            for suffix in (".png", ".orig.png"):
                path = "%s/%s%s" % (base_dir, key, suffix)
                try:
                    m.write(path, png)
                except Exception:
                    m.mkdir(base_dir)
                    m.write(path, png)
        try:
            meta = json.loads(meta_raw.decode("utf-8", "replace")) if meta_raw else {}
            if not isinstance(meta, dict):
                meta = {}
            slots_j = meta.get("slots")
            if not isinstance(slots_j, dict):
                slots_j = {}
            for key, _, _ in slots:
                slots_j[key] = {"fill": True, "focusX": 0.5, "focusY": 0.5, "zoomFill": 1.0, "zoomFit": 1.0}
            meta["slots"] = slots_j
            meta["override"] = True
            m.write(base_dir + "/wallpaper.json", json.dumps(meta, indent=2).encode("utf-8"))
        except Exception:
            pass
        return
    if kind not in KIND_ORDER:
        raise Exception("unknown kind")
    data = raw if raw is not None else getbytes(url, 180)
    if not data:
        raise Exception("下载失败")
    d = "config/SwitchU/steamgriddb/" + tid
    dest = FILES[kind]
    data = compact_png(data, thorough=False)
    try:
        m.write(d + "/" + dest, data)
    except Exception:
        if not m.mkdir(d):
            raise
        m.write(d + "/" + dest, data)
    with _META_LOCK:
        mraw = m.read(d + "/metadata.json")
        meta = {}
        if mraw:
            try:
                meta = json.loads(mraw.decode("utf-8", "replace"))
            except Exception:
                meta = {}
        meta.update({"titleId": int(tid, 16), "title": title, "matcherVersion": 4, "matchScore": 1.0})
        if gid:
            meta.update({"steamGridDbGameId": int(gid), "steamGridDbName": gname or ""})
        if query:
            meta["searchQuery"] = query
        flag, idkey = FLAGS[kind]
        meta[flag] = True
        meta[idkey] = int(cid or 0)
        pk = {"hero": "heroPresentation", "poster": "posterPresentation"}.get(kind)
        if pk:
            meta.pop(pk, None)
        if kind == "icon":
            m.delete(d + "/gridsquare.img")
            meta.pop("gridSquare", None)
            meta.pop("selectedGridSquareId", None)
            meta.pop("selectedGridSquareIndex", None)
        m.write(d + "/metadata.json", json.dumps(meta, indent=2).encode("utf-8"))


def _span_from_key(key):
    try:
        a, b = str(key).lower().split("x", 1)
        return int(a), int(b)
    except Exception:
        return 0, 0


def _slot_family(cols, rows):
    if (cols, rows) in TALL_SPANS:
        return "tall"
    if (cols, rows) in WIDE_SPANS:
        return "wide"
    return "square"


def _clear_family_slots(m, d, meta, family):
    root = meta.get("sizeSlots")
    if not isinstance(root, dict):
        return False
    removed = False
    for key in list(root.keys()):
        c, r = _span_from_key(key)
        if _slot_family(c, r) != family:
            continue
        entry = root.get(key)
        name = ""
        if isinstance(entry, dict):
            name = os.path.basename(str(entry.get("override") or ""))
        if name:
            try:
                m.delete(d + "/" + name)
                removed = True
            except Exception:
                pass
        root.pop(key, None)
        removed = True
    if not root:
        meta.pop("sizeSlots", None)
    return removed


def delete_artwork_category(m, tid, title="", kind="icon", cols=1, rows=1):
    """Delete the selected artwork category (game art or theme wallpaper slot)."""
    if kind in THEME_FILES or kind in ("wallpaper", "lockscreen"):
        # Clear customize wallpaper slot(s): files + slots entry in wallpaper.json.
        if kind == "wallpaper":
            keys = ["home_land", "home_port"]
        elif kind == "lockscreen":
            keys = ["lock_land", "lock_port"]
        else:
            keys = [kind]
        base = "config/SwitchU/customize"
        raw = m.read(base + "/wallpaper.json")
        meta = {}
        if raw:
            try:
                meta = json.loads(raw.decode("utf-8", "replace"))
            except Exception:
                meta = {}
        if not isinstance(meta, dict):
            meta = {}
        slots = meta.get("slots")
        if not isinstance(slots, dict):
            slots = {}
        for k in keys:
            slots.pop(k, None)
            for suffix in (".png", ".orig.png"):
                try:
                    m.delete(base + "/" + k + suffix)
                except Exception:
                    pass
        meta["slots"] = slots
        m.write(base + "/wallpaper.json", json.dumps(meta, indent=2).encode("utf-8"))
        return
    if m is None or not tid or tid == "GLOBAL":
        raise Exception("未选择游戏")
    d = _meta_dir(tid)
    with _META_LOCK:
        raw = m.read(d + "/metadata.json")
        meta = {}
        if raw:
            try:
                meta = json.loads(raw.decode("utf-8", "replace"))
            except Exception:
                meta = {}
        if not isinstance(meta, dict):
            meta = {}
        try:
            meta.setdefault("titleId", int(tid, 16))
        except Exception:
            pass
        if title:
            meta.setdefault("title", title)
        if kind == "custom":
            root = meta.get("sizeSlots")
            if isinstance(root, dict):
                for key, entry in list(root.items()):
                    name = os.path.basename(str(entry.get("override") or "")) if isinstance(entry, dict) else ""
                    if name:
                        try:
                            m.delete(d + "/" + name)
                        except Exception:
                            pass
                meta.pop("sizeSlots", None)
        elif kind == "poster":
            try:
                m.delete(d + "/poster.img")
            except Exception:
                pass
            root = meta.get("sizeSlots")
            tall_ov = False
            if isinstance(root, dict):
                e = root.get("2x3")
                tall_ov = isinstance(e, dict) and bool(e.get("override"))
            if not tall_ov:
                _clear_family_slots(m, d, meta, "tall")
            meta["poster"] = False
            for key in ("selectedPosterId", "selectedPosterIndex", "posterPresentation"):
                meta.pop(key, None)
        elif kind == "gridWide":
            try:
                m.delete(d + "/gridwide.img")
            except Exception:
                pass
            root = meta.get("sizeSlots")
            wide_ov = False
            if isinstance(root, dict):
                for key, entry in root.items():
                    c, r = _span_from_key(key)
                    if _slot_family(c, r) == "wide" and isinstance(entry, dict) and entry.get("override"):
                        wide_ov = True
                        break
            if not wide_ov:
                _clear_family_slots(m, d, meta, "wide")
            meta["gridWide"] = False
            for key in ("selectedGridWideId", "selectedGridWideIndex"):
                meta.pop(key, None)
        elif kind == "hero":
            try:
                m.delete(d + "/hero.img")
            except Exception:
                pass
            meta["hero"] = False
            for key in ("selectedHeroId", "selectedHeroIndex", "heroPresentation"):
                meta.pop(key, None)
        elif kind == "wideHero":
            try:
                m.delete(d + "/widehero.img")
            except Exception:
                pass
            meta["wideHero"] = False
            for key in ("selectedWideHeroId", "selectedWideHeroIndex"):
                meta.pop(key, None)
        elif kind == "logo":
            try:
                m.delete(d + "/logo.img")
            except Exception:
                pass
            meta["logo"] = False
            for key in ("selectedLogoId", "selectedLogoIndex"):
                meta.pop(key, None)
        else:  # icon: clear both 1x1 icon and square cover that could shadow it
            for fn in ("icon.img", "gridsquare.img"):
                try:
                    m.delete(d + "/" + fn)
                except Exception:
                    pass
            meta["icon"] = False
            meta["gridSquare"] = False
            for key in ("selectedIconId", "selectedIconIndex",
                        "selectedGridSquareId", "selectedGridSquareIndex"):
                meta.pop(key, None)
        m.write(d + "/metadata.json", json.dumps(meta, indent=2).encode("utf-8"))


def kind_label(k):
    if k == "custom":
        return "自定义"
    if k in KIND_LABEL:
        return KIND_LABEL[k]
    for l, kk, _, _ in THEME_SLOTS:
        if kk == k:
            return l
    for l, kk in GLOBAL_KINDS:
        if kk == k:
            return l
    return k


def B(parent, text, cmd, accent=False, small=False):
    bg = ACC if accent else CARD2
    hv = ACC2 if accent else HOVER
    b = tk.Button(parent, text=text, command=cmd, bg=bg, fg="#06241e" if accent else ("#ffa9b5" if "删除" in text else TEXT),
                  activebackground=hv, activeforeground="#06241e" if accent else TEXT, relief="flat", bd=0,
                  padx=12 if not small else 9, pady=6 if not small else 4,
                  font=("Microsoft YaHei UI", 9 if not small else 8, "bold" if accent else "normal"),
                  cursor="hand2", highlightthickness=0)
    b.bind("<Enter>", lambda e: b.config(bg=hv))
    b.base_bg = bg
    b.bind("<Leave>", lambda e: b.config(bg=b.base_bg))
    return b


class App(tk.Tk):
    def __init__(self):
        super().__init__()
        self.title("SwitchU 图片管理器")
        self.geometry("1560x920")
        self.minsize(1180, 720)
        # 默认窗口最大化（保留标题栏和任务栏，不是独占全屏）。
        self._is_fullscreen = False
        try:
            self.state("zoomed")
        except Exception:
            pass
        def _toggle_fs(e=None):
            self._is_fullscreen = not getattr(self, "_is_fullscreen", False)
            try:
                self.attributes("-fullscreen", self._is_fullscreen)
            except Exception:
                pass
        self.bind("<F11>", _toggle_fs)
        self.bind("<Escape>", lambda e: (setattr(self, "_is_fullscreen", False), self.attributes("-fullscreen", False)))
        self.configure(bg=BG)
        cfg = {}
        try:
            cfg = json.load(open(CFG, encoding="utf-8"))
        except Exception:
            pass
        self.m = None
        self.connecting = False
        self.optimizing = False
        self.art_writes = 0
        self.apps = []
        self.existing = {}
        self.sizes = {}
        self.visible = []
        self.sel = None
        self.selname = ""
        self.kind = "icon"
        self.cands = []
        self.selcand = None
        self.gid = 0
        self.gname = ""
        self.art_tid = None
        self.loaded_tid = None
        self.matchlist = []
        self.cands_cache = {}
        self.app_gen = 0
        self.art_gen = 0
        self.search_gen = 0
        self.scan_gen = 0
        self.scan_paused = False
        self.page_info = {}
        self.layout_snapshot = None
        self.layout_watch_gen = 0
        self.collapsed_pages = None
        self.theme_mode = False
        self._prev_kind = "icon"
        self.list_items = []
        self.page_headers = {}
        self.photo = {}
        self.pilcache = {}
        self.fetching = set()
        self.dmca_thumb_urls = set()
        self._dmca_retimer = None
        self.art_labels = {}
        self.art_frames = {}
        self.thumb_photos = {}
        self.thumb_pending = {}
        self.thumb_serial = 0
        self.use_disk_thumbs = True
        self.strip_labels = {}
        self.row_thumb_labels = {}
        self.row_frames = {}
        self.row_name_labels = {}
        self.thumbq = queue.Queue()
        self.thumb_workq = queue.PriorityQueue()
        for _ in range(3):
            threading.Thread(target=self._thumb_worker, daemon=True).start()
        self.prog_token = 0
        self.page_index = 0
        self.page_limit = 36
        self.filter_job = None
        self.visible_index = {}
        self.selected_frame = None
        self.downloads = queue.Queue()
        self.download_started = False
        self.grid_urls = set()
        self.grid_total = 0
        self.grid_done = 0
        try:
            st = ttk.Style(self)
            st.theme_use("clam")
            st.configure("S.Horizontal.TProgressbar", troughcolor=BG, background=ACC,
                         bordercolor=LINE, lightcolor=ACC, darkcolor=ACC)
            st.configure("TCombobox", fieldbackground=CARD2, background=CARD2, foreground=TEXT,
                         arrowcolor=MUTED, bordercolor=LINE, lightcolor=LINE, darkcolor=LINE)
            st.map("TCombobox", fieldbackground=[("readonly", CARD2)], foreground=[("readonly", TEXT)])
        except Exception:
            pass

        # ---------- top app bar ----------
        bar = tk.Frame(self, bg=BG, height=68)
        bar.pack(fill="x")
        bar.pack_propagate(False)
        mark = tk.Canvas(bar, width=40, height=40, highlightthickness=0, bg=BG)
        mark.pack(side="left", padx=(18,8))
        mark.create_rectangle(1,3,28,30,fill="#958bff",outline="")
        mark.create_rectangle(8,10,38,37,fill=ACC,outline=BG,width=2)
        mark.create_polygon(12,31,20,18,26,26,30,22,35,31,fill="#103339")
        mark.create_oval(27,15,32,20,fill="#103339",outline="")
        tk.Label(bar, text="SwitchU", bg=BG, fg=TEXT, font=("Segoe UI", 18, "bold")).pack(side="left", padx=(0, 8))
        tk.Label(bar, text="图片管理", bg=BG, fg=MUTED, font=("Microsoft YaHei UI", 11)).pack(side="left", padx=(0, 14))
        self.status = tk.Label(bar, text="● 未连接", bg=PANEL, fg=MUTED, font=("Microsoft YaHei UI", 9))
        self.status.configure(bg=BG, anchor="w", width=30)
        pf = tk.Frame(bar, bg=BG)
        pf.pack(side="right", padx=(6, 14))
        self.plbl = tk.Label(pf, text="0%", bg=BG, fg=TEXT, font=("Microsoft YaHei UI", 9))
        self.plbl.pack(side="left", padx=(0, 8))
        self.pb = ttk.Progressbar(pf, mode="determinate", length=108, style="S.Horizontal.TProgressbar")
        self.pb.pack(side="left", pady=14)
        B(bar, "连接设置", self.open_settings, accent=True).pack(side="right", padx=(0, 10))
        B(bar, "壁纸 / 锁屏", self.toggle_theme_mode, small=True).pack(side="right", padx=(0, 6))
        self.status.pack(side="left", fill="x", expand=True, padx=12)
        self._build_settings_window(cfg, bar)

        # ---------- body ----------
        body = tk.Frame(self, bg=BG)
        body.pack(fill="both", expand=True)
        left = tk.Frame(body, bg=PANEL, width=680)
        left.pack(side="left", fill="y")
        left.pack_propagate(False)
        hdr = tk.Frame(left, bg=PANEL)
        hdr.pack(fill="x", padx=14, pady=(14, 6))
        tk.Label(hdr, text="游戏库", bg=PANEL, fg=TEXT, font=("Microsoft YaHei UI", 13, "bold")).pack(side="left")
        self.countlbl = tk.Label(hdr, text="", bg=PANEL, fg=MUTED, font=("Microsoft YaHei UI", 9))
        self.countlbl.pack(side="left", padx=(8, 0))
        B(hdr, "刷新", self.rescan, small=True).pack(side="right")
        B(hdr, "优化图片", self.optimize_images, small=True).pack(side="right", padx=8)
        self.filter = tk.Entry(left, bg=CARD, fg=TEXT, insertbackground=TEXT, relief="flat",
                               font=("Microsoft YaHei UI", 10), highlightthickness=1, highlightbackground=LINE, highlightcolor=ACC)
        self.filter.pack(fill="x", padx=14, pady=(0, 8), ipady=6)
        self.filter.insert(0, "筛选游戏...")
        self.filter.bind("<FocusIn>", self.clear_ph)
        self.filter.bind("<KeyRelease>", self._filter_later)
        self.bind("<Control-f>", lambda e: self.filter.focus_set())
        lhead = tk.Frame(left, bg=CARD, height=30)
        self.lhead = lhead
        lhead.pack(fill="x", padx=(10, 22))
        lhead.pack_propagate(False)
        lhead.grid_rowconfigure(0, weight=1)
        lhead.grid_columnconfigure(0, minsize=GAME_COL_W, weight=0)
        for _c in range(1, 7):
            lhead.grid_columnconfigure(_c, minsize=KIND_COL_W, weight=0)
        lhead.grid_columnconfigure(7, weight=1)
        tk.Label(lhead, text="游戏", bg=CARD, fg=MUTED, font=("Microsoft YaHei UI", 9, "bold"),
                 anchor="w").grid(row=0, column=0, sticky="nsew", padx=(10, 2))
        for _i, _k in enumerate(KIND_ORDER, start=1):
            tk.Label(lhead, text=KIND_LABEL[_k], bg=CARD, fg=MUTED, font=("Microsoft YaHei UI", 9, "bold"),
                     anchor="center").grid(row=0, column=_i, sticky="nsew")
        lwrap = tk.Frame(left, bg=PANEL)
        lwrap.pack(fill="both", expand=True, padx=(8, 2), pady=(2, 10))
        self.lcanvas = tk.Canvas(lwrap, bg=PANEL, highlightthickness=0)
        lsb = tk.Scrollbar(lwrap, command=self.lcanvas.yview)
        self.lcanvas.configure(yscrollcommand=lsb.set)
        lsb.pack(side="right", fill="y")
        self.lcanvas.pack(side="left", fill="both", expand=True)
        self.lrows = tk.Frame(self.lcanvas, bg=PANEL)
        self.lwin = self.lcanvas.create_window((0, 0), window=self.lrows, anchor="nw")
        self.lrows.bind("<Configure>", lambda e: self.lcanvas.configure(scrollregion=self.lcanvas.bbox("all")))
        self.lcanvas.bind("<Configure>", lambda e: self.lcanvas.itemconfigure(self.lwin, width=e.width))

        right = tk.Frame(body, bg=BG)
        right.pack(side="left", fill="both", expand=True)
        head = tk.Frame(right, bg=BG)
        head.pack(fill="x", padx=18, pady=(14, 4))
        self.gametitle = tk.Label(head, text="请选择游戏", bg=BG, fg=TEXT, font=("Microsoft YaHei UI", 15, "bold"), anchor="w")
        self.gametitle.pack(side="left")
        self.badge = tk.Label(head, text="", bg=BG, fg=ACC, font=("Microsoft YaHei UI", 9, "bold"))
        self.badge.pack(side="left", padx=(10, 0))
        self.curframe = tk.Frame(right, bg=BG)
        self.curframe.pack(fill="x", padx=18, pady=(2, 4))
        kinds = tk.Frame(right, bg=BG)
        kinds.pack(fill="x", padx=18, pady=(4, 8))
        self.kinds_frame = kinds
        self.kindbtns = {}
        for label, k in SEARCH_KINDS:
            b = B(kinds, label, lambda kk=k: self.set_kind(kk), small=True)
            b.pack(side="left", padx=(0, 6))
            self.kindbtns[k] = b
        self.themeframe = tk.Frame(right, bg=BG)
        self.themebtns = {}
        for label, k, _w, _h in THEME_SLOTS:
            b = B(self.themeframe, label, lambda kk=k: self.set_kind(kk), small=True)
            b.pack(side="left", padx=(0, 6))
            self.themebtns[k] = b
        row = tk.Frame(right, bg=BG)
        row.pack(fill="x", padx=18, pady=(0, 8))
        self.query = tk.Entry(row, bg=CARD, fg=TEXT, insertbackground=TEXT, relief="flat", width=34,
                              font=("Microsoft YaHei UI", 10), highlightthickness=1, highlightbackground=LINE, highlightcolor=ACC)
        self.query.configure(width=15)
        self.query.pack(side="left", ipady=6, fill="x", expand=True)
        self._query_edited = False
        self.query.bind("<Return>", lambda e: self.search())
        self.query.bind("<KeyRelease>", lambda e: setattr(self, "_query_edited", True))
        self.query.bind("<FocusOut>", self._save_manual_query_on_blur)
        B(row, "搜索", self.search, accent=True, small=True).pack(side="left", padx=6)
        self.matchbox = ttk.Combobox(row, width=16, state="readonly")
        self.matchbox.pack(side="left", padx=4, ipady=3, fill="x", expand=True)
        self.matchbox.bind("<<ComboboxSelected>>", self.pick_match)
        # bottom action bar
        act = tk.Frame(right, bg=PANEL, height=54)
        act.pack(side="bottom", fill="x")
        act.pack_propagate(False)
        act.configure(padx=6)
        self.tokind = ttk.Combobox(act, values=[l for l, _ in KINDS], width=9, state="readonly")
        self.tokind.set(KIND_LABEL["icon"])
        self.tokind.pack(side="left", padx=(0, 10), ipady=3)
        B(act, "设为此类", self.apply_other, small=True).pack(side="left", padx=4)
        B(act, "本地图片", self.apply_local, small=True).pack(side="right", padx=(4, 18))
        B(act, "应用选中", self.apply_sel, accent=True).pack(side="right", padx=4)
        B(act, "删除当前类", self.delete_icon, small=True).pack(side="right", padx=4)
        self.pager = tk.Frame(right, bg=BG)
        self.page_prev = B(self.pager, "‹  上一页", lambda: self.turn_page(-1), small=True)
        self.page_prev.pack(side="left")
        self.page_next = B(self.pager, "下一页  ›", lambda: self.turn_page(1), small=True)
        self.page_next.pack(side="right")
        self.page_label = tk.Label(self.pager, bg=BG, fg=MUTED, font=("Microsoft YaHei UI",9))
        self.page_label.pack(expand=True)
        wrap = tk.Frame(right, bg=BG)
        self.gallery_wrap = wrap
        wrap.pack(fill="both", expand=True, padx=10, pady=(0, 6))
        self.canvas = tk.Canvas(wrap, bg=BG, highlightthickness=0)
        sb = tk.Scrollbar(wrap, command=self.canvas.yview)
        self.canvas.configure(yscrollcommand=sb.set)
        sb.pack(side="right", fill="y")
        self.canvas.pack(side="left", fill="both", expand=True)
        self.gridf = tk.Frame(self.canvas, bg=BG)
        self.cwin = self.canvas.create_window((0, 0), window=self.gridf, anchor="nw")
        self.gridf.bind("<Configure>", lambda e: self.canvas.configure(scrollregion=self.canvas.bbox("all")))
        self.canvas.bind("<MouseWheel>", self._wheel_grid)
        self.canvas.bind("<Configure>", self._on_canvas_resize)
        self.lcanvas.bind("<MouseWheel>", self._wheel_list)
        self._welcome()
        self.after(25, self.pump_thumbs)
        self.set_kind("icon", False)
        self.protocol("WM_DELETE_WINDOW", self.on_close)

    def _welcome(self):
        card = tk.Frame(self.gridf,bg=CARD,padx=24,pady=26)
        card.pack(fill="x",padx=12,pady=22)
        scene = tk.Canvas(card,bg=CARD,width=244,height=122,highlightthickness=0)
        scene.pack()
        scene.create_polygon(20,28,202,2,217,94,36,120,fill="#354a75")
        scene.create_rectangle(32,12,212,110,fill="#7771c9",outline="")
        scene.create_oval(140,27,181,68,fill="#ffdfa4",outline="")
        scene.create_polygon(32,72,78,40,142,83,212,46,212,110,32,110,fill="#365875")
        scene.create_polygon(32,70,122,91,212,67,212,110,32,110,fill="#27727e")
        scene.create_polygon(32,93,126,101,212,87,212,110,32,110,fill=ACC)
        tk.Label(card,text="连接你的 Switch",bg=CARD,fg=TEXT,font=("Microsoft YaHei UI",16,"bold")).pack(pady=(14,6))
        tk.Label(card,text="通过局域网 FTP 或 USB MTP 管理游戏图片",bg=CARD,fg=MUTED,font=("Microsoft YaHei UI",10)).pack()
        B(card,"连接主机",self.open_settings,accent=True).pack(pady=(16,0))
        self.library_hint = tk.Label(self.lrows, text="连接主机后，这里会按桌面页码列出游戏。",fg=MUTED,bg=PANEL,font=("Microsoft YaHei UI",10))
        self.library_hint.pack(pady=36)

    def _filter_later(self, event=None):
        if self.filter_job is not None:
            self.after_cancel(self.filter_job)
        self.filter_job = self.after(110, self.fill_rows)

    def _build_settings_window(self, cfg, parent):
        w = tk.Toplevel(self)
        try:
            w.transient(self)
        except Exception:
            pass
        self.settings_win = w
        w.title("连接设置")
        w.configure(bg=PANEL)
        w.resizable(False, False)
        w.withdraw()
        w.protocol("WM_DELETE_WINDOW", self.hide_settings)
        box = tk.Frame(w, bg=PANEL, padx=22, pady=18)
        box.pack(fill="both", expand=True)
        tk.Label(box, text="连接 Switch", bg=PANEL, fg=TEXT, font=("Microsoft YaHei UI", 13, "bold")).grid(row=0, column=0, columnspan=3, sticky="w", pady=(0, 10))
        def field(label, row_, col_, width=34, mono=False, value=""):
            tk.Label(box, text=label, bg=PANEL, fg=MUTED, font=("Microsoft YaHei UI", 9)).grid(row=row_, column=col_, sticky="w", pady=(0, 2), padx=(0, 10))
            e = tk.Entry(box, bg=CARD, fg=TEXT, insertbackground=TEXT, relief="flat", width=width,
                         font=("Consolas" if mono else "Microsoft YaHei UI", 10),
                         highlightthickness=1, highlightbackground=LINE, highlightcolor=ACC)
            e.insert(0, value)
            e.grid(row=row_ + 1, column=col_, sticky="w", ipady=5, pady=(0, 10), padx=(0, 10))
            e.bind("<FocusOut>", lambda ev: self.save_cfg())
            return e
        self.key = field("SteamGridDB API Key", 1, 0, 44, True, cfg.get("api_key", ""))
        self.key.grid_configure(columnspan=3)
        self.key.configure(show="•")
        self.mode = ttk.Combobox(box, values=["USB MTP", "FTP"], width=12, state="readonly")
        self.mode.set(cfg.get("mode", "FTP"))
        tk.Label(box, text="连接方式", bg=PANEL, fg=MUTED, font=("Microsoft YaHei UI", 9)).grid(row=4, column=0, sticky="w", padx=(0, 10))
        self.mode.grid(row=5, column=0, sticky="w", padx=(0, 10), pady=(0, 10), ipady=3)
        self.host = field("FTP 地址", 4, 1, 20, True, cfg.get("host", "192.168.1.50"))
        self.port = field("端口", 4, 2, 7, True, cfg.get("port", "5000"))
        self.dev = field("MTP 设备名（可留空）", 6, 0, 22, False, cfg.get("dev", ""))
        B(box, "连接 Switch", self.connect, accent=True).grid(row=7, column=2, sticky="e", pady=(4, 0))
        B(box, "关闭", self.hide_settings, small=True).grid(row=7, column=1, sticky="e", pady=(4, 0))

    def open_settings(self):
        try:
            self.settings_win.deiconify()
            self.settings_win.lift()
            self.settings_win.focus_force()
        except Exception:
            pass

    def hide_settings(self):
        try:
            self.save_cfg()
            self.settings_win.withdraw()
        except Exception:
            pass

    # ---- misc UI ----
    def _wheel_grid(self, e):
        self.canvas.yview_scroll(int(-e.delta / 120), "units")

    def _wheel_list(self, e):
        self.lcanvas.yview_scroll(int(-e.delta / 120), "units")

    def _grid_layout(self, w):
        w = int(w) if w and w > 50 else 800
        cols = max(2, min(8, (w - 4) // 194))
        tile_w = int((w - 4 - (cols - 1) * 10) / cols) - 10
        tile_w = max(140, min(320, tile_w))
        return cols, tile_w

    def _make_photo(self, url, tile_w):
        master = self.pilcache.get(url)
        if master is None:
            return None
        key = (url, int(tile_w))
        ph = self.photo.get(key)
        if ph is not None:
            return ph
        disp = master.copy()
        disp.thumbnail((max(80, int(tile_w)), max(90, int(tile_w * 1.2))))
        ph = ImageTk.PhotoImage(disp)
        self.photo[key] = ph
        return ph

    def _regrid(self):
        pass

    def _on_canvas_resize(self, e):
        try:
            self.canvas.itemconfigure(self.cwin, width=max(10, e.width))
        except Exception:
            pass
        if not self.cands:
            return
        layout = self._grid_layout(e.width)
        if layout != getattr(self, "grid_layout", None):
            self.grid_layout = layout
            self.grid_refit_token = getattr(self, "grid_refit_token", 0) + 1
            tok = self.grid_refit_token

            def refit():
                if tok != self.grid_refit_token:
                    return
                if self.cands and self.art_frames:
                    self.show_art(self.cands, refit=True)
            self.after(180, refit)

    def _wheel_bind(self, w, fn):
        w.bind("<MouseWheel>", fn)

    def save_cfg(self):
        try:
            json.dump({"api_key": self.key.get().strip(), "dev": self.dev.get().strip(), "mode": self.mode.get(),
                       "host": self.host.get().strip(), "port": self.port.get().strip()},
                      open(CFG, "w", encoding="utf-8"), indent=2)
        except Exception:
            pass

    def clear_ph(self, e):
        if self.filter.get() == "筛选游戏...":
            self.filter.delete(0, "end")

    def msg(self, t):
        self.status.config(text="● " + t, fg="#7ee787")

    def err(self, t):
        self.status.config(text="● " + str(t)[:90], fg="#ff7b72")

    # ---- progress bar ----
    def prog_det(self, done, total, text=""):
        self.prog_token += 1
        try:
            self.pb.stop()
            total = max(1, int(total))
            d = max(0, min(int(done), total))
            pct = int(round(100.0 * d / total))
            self.pb.config(mode="determinate", maximum=total, value=d)
            self.plbl.config(text=("%s  %d%%" % (text, pct)) if text else "%d%%" % pct)
        except Exception:
            pass

    def prog_busy(self, text=""):
        self.prog_token += 1
        try:
            self.pb.stop()
            self.pb.config(mode="indeterminate")
            self.pb.start(55)
            self.plbl.config(text=(text + " …") if text else "…")
        except Exception:
            pass

    def prog_done(self, text="完成"):
        self.prog_token += 1
        tok = self.prog_token
        try:
            self.pb.stop()
            self.pb.config(mode="determinate", maximum=100, value=100)
            self.plbl.config(text=((text + "  ") if text else "") + "100%")
        except Exception:
            pass

        def clear():
            if self.prog_token == tok:
                self.prog_idle()
        try:
            self.after(1800, clear)
        except Exception:
            pass

    def prog_idle(self):
        self.prog_token += 1
        try:
            self.pb.stop()
            self.pb.config(mode="determinate", value=0)
            self.plbl.config(text="0%")
        except Exception:
            pass

    # ---- connection ----
    def stop_backend(self):
        self.layout_watch_gen = getattr(self, "layout_watch_gen", 0) + 1
        m = self.m
        self.m = None
        if m is None:
            return
        try:
            if isinstance(m, Mtp):
                m.close()
            elif isinstance(m, Ftp):
                m.close()
            else:
                try:
                    m.f.quit()
                except Exception:
                    pass
        except Exception:
            pass

    def optimize_images(self):
        m = self.m
        if self.optimizing or self.connecting or self.art_writes:
            self.msg("请等待当前操作完成")
            return
        if not m:
            self.msg("请先连接新版 SwitchU")
            self.open_settings()
            return
        if not messagebox.askyesno("无损优化已有图片", "由电脑读取并无损优化已有图片和缓存，确认后会将结果写回主机。\n请保持新版 SwitchU 在桌面，期间不要编辑图片或关机。"):
            return
        self.optimizing = True
        self.prog_busy("扫描中")
        self.msg("电脑正在扫描已有图片…")
        dialog = tk.Toplevel(self)
        dialog.title("无损优化已有图片")
        dialog.configure(bg=PANEL)
        dialog.transient(self)
        dialog.resizable(False,False)
        dialog.geometry("460x206+%d+%d"%(self.winfo_rootx()+self.winfo_width()//2-210,self.winfo_rooty()+self.winfo_height()//2-80))
        info = tk.Label(dialog,text="电脑正在扫描图片和缓存…",font=("Microsoft YaHei UI", 11),bg=PANEL,fg=TEXT)
        info.pack(pady=(22,14))
        bar = ttk.Progressbar(dialog, length=350,mode="indeterminate")
        bar.pack(); bar.start(50)
        tk.Label(dialog,text="请保持主机亮屏，优化期间请勿编辑图片",bg=PANEL,fg=MUTED).pack(pady=14)
        cancel = threading.Event()
        def stop():
            cancel.set()
            stop_button.config(text="正在停止…",state="disabled")
        stop_button = tk.Button(dialog,text="停止优化",command=stop,bg=CARD,fg=ACC,relief="flat",padx=16,pady=4)
        stop_button.pack()
        dialog.protocol("WM_DELETE_WINDOW", stop)
        dialog.grab_set()

        def show(done,total,summary):
            if total:
                bar.stop(); bar.configure(mode="determinate",maximum=total,value=done)
                self.prog_det(done,total,"优化")
                info.config(text="%d / %d  ·  %s"%(done,total,summary))

        def finish(result,failed):
            self.optimizing = False
            dialog.grab_release(); dialog.destroy()
            if failed:
                self.err(result); self.prog_idle()
                messagebox.showerror("优化已中断",result)
            else:
                self.msg(result.splitlines()[-1]); self.prog_done("优化结束")
                messagebox.showinfo("无损优化已有图片",result)

        def work():
            try:
                result = optimize_existing(m,lambda *args:self.after(0,show,*args),lambda:m is self.m and not cancel.is_set())
            except Exception as e:
                self.after(0,finish,str(e),True)
            else:
                self.after(0,finish,result,False)
        threading.Thread(target=work,daemon=True).start()

    def connect(self):
        if self.connecting or self.optimizing:
            return
        self.save_cfg()
        mode = self.mode.get()
        host = self.host.get().strip()
        port = self.port.get().strip()
        dev = self.dev.get().strip()
        self.stop_backend()
        self.connecting = True
        self.msg("正在连接...（USB MTP 首次连接可能需要几秒）")
        self.prog_busy("正在连接 Switch...")
        self.app_gen += 1
        self.art_gen += 1
        self.search_gen += 1
        self.scan_gen += 1

        def work():
            m = None
            try:
                if mode == "FTP":
                    m = Ftp(host, port)
                    data = m.read("config/SwitchU/applist.bin")
                    if data is None:
                        raise Exception("读取 applist.bin 失败：" + (getattr(m, "last_err", "") or "请确认 Switch 已开启 FTP，地址和端口正确"))
                else:
                    m = Mtp(dev)
                    data = m.read("config/SwitchU/applist.bin")
                    if data is None:
                        raise Exception(getattr(m, "last_err", "") or "读取 applist.bin 失败（未读取到 MTP 存储）")
                apps = parse_apps(data)
                lay = m.read("config/SwitchU/layout.json")
                settings_data = m.read("config/SwitchU/settings.json")
                folders_data = m.read("config/SwitchU/folders.json")
                sizes = parse_layout_sizes(lay)
                if isinstance(m, Mtp) and not m._ensure():
                    raise IOError(m.last_err or "USB 连接已中断，请重新连接主机")
                page_order = parse_page_order(lay, settings_data, folders_data)
            except Exception as e:
                try:
                    if m is not None and isinstance(m, Mtp):
                        m.close()
                except Exception:
                    pass
                self.after(0, lambda e=e: self._connect_fail(e))
                return

            def done():
                self.connecting = False
                self.m = m
                self.apps = apps
                self._apply_layout_order(page_order, lay, settings_data, folders_data)
                self.existing = {}
                self.sizes = sizes
                self.sel = None
                self.selname = ""
                self.loaded_tid = None
                self.art_tid = None
                self.gid = 0
                self.gname = ""
                self.cands = []
                self.selcand = None
                self.pager.pack_forget()
                self.grid_urls = set()
                self.photo = {}
                self.pilcache = {}
                self.fetching = set()
                self.cands_cache = {}
                self.thumb_photos = {}
                self.thumb_pending.clear()
                self.use_disk_thumbs = True
                self.matchlist = []
                self.matchbox["values"] = []
                for w in self.gridf.winfo_children():
                    w.destroy()
                self.art_labels = {}
                self.art_frames = {}
                self.gametitle.config(text="请选择游戏")
                self.badge.config(text="")
                self.show_current()
                self.fill_rows()
                self.hide_settings()
                if not apps:
                    self.err("已连接，但没有读取到游戏列表")
                else:
                    self.msg("已连接 " + mode + "，%d 个游戏，正在扫描已修改图片..." % len(apps))
                self.scan_existing_async(self.layout_snapshot)
                self.start_layout_watch()
            self.after(0, done)

        threading.Thread(target=work, daemon=True).start()

    def _connect_fail(self, e):
        self.connecting = False
        self.err("连接失败")
        self.prog_idle()
        self.open_settings()
        try:
            messagebox.showerror("连接失败", str(e)[:2500])
        except Exception:
            pass

    def rescan(self):
        if not self.m:
            self.msg("请先连接 Switch")
            return
        # Explicit refresh must also pick up artwork replaced by another client.
        self.thumb_pending.clear()
        self.thumb_photos.clear()
        self.use_disk_thumbs = False
        self.scan_existing_async()

    def _apply_layout_order(self, order, layout_data, settings_data, folders_data):
        # Update page numbers + per-page ordering without losing selection or
        # already-scanned artwork state.
        self.page_info = {tid: p for tid, (p, _) in order.items()}
        placed = []
        rest = []
        for item in self.apps:
            if item[0] in order:
                placed.append(item)
            else:
                rest.append(item)
        placed.sort(key=lambda it: order[it[0]][1])
        rest.sort(key=lambda it: it[1].lower())
        self.apps = placed + rest
        self.layout_snapshot = (bytes(layout_data or b""),
                                bytes(settings_data or b""),
                                bytes(folders_data or b""))

    def _usb_lost(self, m):
        if self.m is not m:
            return
        self.scan_gen += 1
        self.thumb_pending.clear()
        self.stop_backend()
        self.prog_idle()
        self.err("USB 连接已中断，请在连接设置中重新连接主机")

    def start_layout_watch(self):
        m = self.m
        if m is None:
            return
        self.layout_watch_gen = getattr(self, "layout_watch_gen", 0) + 1
        gen = self.layout_watch_gen

        def work():
            while gen == self.layout_watch_gen and m is self.m:
                time.sleep(4.0)
                if gen != self.layout_watch_gen or m is not self.m:
                    return
                if isinstance(m, Mtp):
                    if not m._ensure():
                        self.after(0, self._usb_lost, m)
                        return
                    if self.thumb_pending or self.art_writes or m.lock.locked():
                        continue
                if self.optimizing:
                    continue
                try:
                    lay = m.read("config/SwitchU/layout.json")
                    setd = m.read("config/SwitchU/settings.json")
                    fold = m.read("config/SwitchU/folders.json")
                except Exception:
                    continue
                if isinstance(m, Mtp) and not m._ensure():
                    self.after(0, self._usb_lost, m)
                    return
                snap = (bytes(lay or b""), bytes(setd or b""), bytes(fold or b""))
                if snap == getattr(self, "layout_snapshot", None):
                    continue
                try:
                    order = parse_page_order(lay, setd, fold)
                except Exception:
                    continue

                def apply():
                    if gen != self.layout_watch_gen or m is not self.m:
                        return
                    self._apply_layout_order(order, lay, setd, fold)
                    self.fill_rows()
                    if self.sel:
                        self.show_current()
                    self.msg("已同步桌面布局与页码顺序")
                self.after(0, apply)
        threading.Thread(target=work, daemon=True).start()

    def scan_existing_async(self, snapshot=None):
        m = self.m
        if m is None:
            return
        self.scan_gen += 1
        g = self.scan_gen
        self.prog_busy("正在扫描已修改图片...")

        def work():
            if snapshot is not None:
                lay, setd, fold = snapshot
            else:
                lay = m.read("config/SwitchU/layout.json")
                setd = m.read("config/SwitchU/settings.json")
                fold = m.read("config/SwitchU/folders.json")
            try:
                order = parse_page_order(lay, setd, fold)
            except Exception:
                order = None
            sizes = parse_layout_sizes(lay)
            rec = m.ls_recursive("config/SwitchU/steamgriddb")
            # Some FTP servers accept LIST -R but return only the top level.
            if rec and not any('/' in str(e.get('name', '')).replace('\\', '/').strip('/') for e in rec):
                rec = None
            if rec is not None:
                entries = {}
                for e in rec:
                    nm = str(e.get("name", "")).replace("\\", "/").strip("/")
                    parts = [p for p in nm.split("/") if p]
                    if not parts:
                        continue
                    if len(parts) == 1:
                        tid = parts[0].upper()
                        if len(tid) == 16 and all(ch in "0123456789ABCDEF" for ch in tid):
                            entries.setdefault(tid, set())
                        continue
                    tid = parts[-2].upper()
                    if len(tid) != 16 or any(ch not in "0123456789ABCDEF" for ch in tid):
                        continue
                    fn = parts[-1]
                    ks = entries.setdefault(tid, set())
                    for k, f in FILES.items():
                        if fn == f:
                            ks.add(k)
                existing_fast = {t: [k for k in KIND_ORDER if k in ks] for t, ks in entries.items()}
                found_fast = sum(1 for v in existing_fast.values() if v)

                def reset_fast():
                    if g != self.scan_gen or m is not self.m:
                        return
                    if order is not None:
                        self._apply_layout_order(order, lay, setd, fold)
                    self.sizes = sizes
                    self.existing = existing_fast
                    self.fill_rows()
                    self.show_current()
                    self.update_badge()
                    self.msg("已连接：%d 个游戏，%d 个有已修改图片" % (len(self.apps), found_fast))
                    self.prog_done("扫描完成：%d 个游戏有已修改图片" % found_fast)
                self.after(0, reset_fast)
                return
            dirs = m.ls("config/SwitchU/steamgriddb")
            if dirs is None:
                err = getattr(m, "last_err", "") or "无法读取 steamgriddb 目录"

                def failed():
                    if g == self.scan_gen and m is self.m:
                        self.err("读取已修改列表失败: " + err[:80])
                        self.prog_idle()
                self.after(0, failed)
                return
            tids = []
            for e in dirs:
                nm = e.get("name", "").upper()
                if len(nm) == 16 and all(ch in "0123456789ABCDEF" for ch in nm):
                    tids.append(nm)
            found = [0]
            done = [0]

            def reset():
                if g != self.scan_gen or m is not self.m:
                    return
                if order is not None:
                    self._apply_layout_order(order, lay, setd, fold)
                self.sizes = sizes
                self.existing = {t: [] for t in tids}
                self.fill_rows()
                self.show_current()
                self.update_badge()
                if tids:
                    self.prog_det(0, len(tids), "扫描已修改图片 0/%d" % len(tids))
                else:
                    self.prog_done("没有已修改的图片")
            self.after(0, reset)
            for t in tids:
                if g != self.scan_gen or m is not self.m:
                    return
                # Cooperative interleave: give interactive reads and row thumbnails
                # a slot on every iteration; scan itself keeps running (no pause).
                time.sleep(0.012)
                if g != self.scan_gen or m is not self.m:
                    return
                if isinstance(m, Mtp) and not m._ensure():
                    self.after(0, self._usb_lost, m)
                    return
                ks = self.existing_kinds(t, m, sizes)
                done[0] += 1
                if ks:
                    found[0] += 1

                def apply(t=t, ks=ks, d=done[0]):
                    if g != self.scan_gen or m is not self.m:
                        return
                    self.existing[t] = ks
                    self.update_row(t)
                    if t == self.sel:
                        self.show_current()
                        self.update_badge()
                    self.prog_det(d, max(1, len(tids)), "扫描已修改图片 %d/%d" % (d, len(tids)))
                self.after(0, apply)

            def finished():
                if g != self.scan_gen or m is not self.m:
                    return
                self.update_badge()
                self.msg("已连接：%d 个游戏，%d 个有已修改图片" % (len(self.apps), found[0]))
                if tids:
                    self.prog_done("扫描完成：%d 个游戏有已修改图片" % found[0])
            self.after(0, finished)
        threading.Thread(target=work, daemon=True).start()

    # ---- device helpers ----
    def kinds_in_dir(self, tid, m):
        out = set()
        for e in (m.ls("config/SwitchU/steamgriddb/" + tid) or []):
            nm = e.get("name", "")
            for k, fn in FILES.items():
                if nm == fn:
                    out.add(k)
        return out

    def game_size(self, tid, sizes=None):
        return (sizes if sizes is not None else self.sizes).get(tid, (1, 1))

    def dest_file(self, tid, kind, sizes=None):
        if kind == "custom":
            cols, rows = self.game_size(tid, sizes)
            return custom_file_name(cols, rows)
        return FILES.get(kind, "")

    def existing_kinds(self, tid, m=None, sizes=None):
        m = m or self.m
        if m is None:
            return []
        entries = m.ls("config/SwitchU/steamgriddb/" + tid)
        if entries is None:
            return list(self.existing.get(tid, []))
        files = set()
        for e in entries:
            files.add(e.get("name", ""))
        ks = set()
        for k, fn in FILES.items():
            if fn in files:
                ks.add(k)
        if not ks and "metadata.json" in files:
            try:
                b = m.read("config/SwitchU/steamgriddb/" + tid + "/metadata.json")
                if b:
                    meta = json.loads(b.decode("utf-8", "replace"))
                    for k, (flag, _) in FLAGS.items():
                        if meta.get(flag):
                            ks.add(k)
            except Exception:
                pass
        return [k for k in KIND_ORDER if k in ks]

    def english_name(self, tid, m=None):
        m = m or self.m
        if m is None:
            return "", ""
        try:
            b = m.read("config/SwitchU/control_cache/" + tid + ".meta")
            if b and len(b) > 625 + 0x201:
                en = b[625:625 + 0x201].split(b"\0")[0].decode("utf-8", "replace").strip()
                nm = b[112:112 + 0x201].split(b"\0")[0].decode("utf-8", "replace").strip()
                if en:
                    return en, nm or en
        except Exception:
            pass
        return "", ""

    def refresh_tid(self, tid):
        m = self.m
        if m is None:
            return

        def work():
            ks = self.existing_kinds(tid, m)

            def go():
                if m is not self.m:
                    return
                self.existing[tid] = ks
                self.update_row(tid)
                if (self.sel or "GLOBAL") == tid:
                    self.show_current()
            self.after(0, go)
        threading.Thread(target=work, daemon=True).start()

    # ---- game list rows ----
    def update_badge(self):
        try:
            ks = len(self.existing.get(self.sel or "", []))
            self.badge.config(text=("已修改  %d/6" % ks) if self.sel else "")
            if self.apps:
                mods = sum(1 for t in self.existing if self.existing.get(t))
                self.countlbl.config(text="%d 个游戏 · %d 个已修改" % (len(self.apps), mods))
        except Exception:
            pass

    def fill_rows(self):
        f = "" if self.filter.get() == "筛选游戏..." else self.filter.get().lower()
        self.visible = [a for a in self.apps if f in a[1].lower() or f in a[0].lower()]
        self.visible_index = {a[0]: i for i,a in enumerate(self.visible)}
        self.update_badge()
        for w in self.lrows.winfo_children():
            w.destroy()
        self.row_frames = {}
        self.row_name_labels = {}
        self.row_thumb_labels = {}
        self.list_items = []
        self.page_headers = {}
        groups = []
        gmap = {}
        for tid, name in self.visible:
            pg = self.page_info.get(tid, 0)
            if pg not in gmap:
                gmap[pg] = []
                groups.append(pg)
            gmap[pg].append((tid, name))
        for pg in groups:
            items = gmap[pg]
            collapsed = not f and (self.collapsed_pages is None or pg in self.collapsed_pages)
            hdr = tk.Frame(self.lrows, bg=CARD2, cursor="hand2")
            arrow = "▸" if collapsed else "▾"
            title = ("第 %d 页" % pg) if pg else "未放置"
            hl = tk.Label(hdr, text="%s  %s  （%d 个游戏）" % (arrow, title, len(items)), bg=CARD2, fg=TEXT,
                          font=("Microsoft YaHei UI", 9, "bold"), anchor="w", padx=10, pady=5)
            hl.pack(fill="x")
            for wd in (hdr, hl):
                wd.bind("<Button-1>", lambda e, p=pg: self.toggle_page(p))
                self._wheel_bind(wd, self._wheel_list)
            self.page_headers[pg] = hdr
            self.list_items.append(("h", pg))
            if collapsed:
                continue
            for tid, name in items:
                fr = self.make_row(tid, name)
                self.row_frames[tid] = fr
                self.list_items.append(("r", tid))
        for kind, key in self.list_items:
            w = self.page_headers.get(key) if kind == "h" else self.row_frames.get(key)
            if w is not None and w.winfo_exists():
                w.pack(fill="x", padx=0, pady=1)

    def toggle_page(self, pg):
        if self.collapsed_pages is None:
            self.collapsed_pages = set(self.page_headers.keys())
        if pg in self.collapsed_pages:
            self.collapsed_pages.discard(pg)
        else:
            self.collapsed_pages.add(pg)
        self.fill_rows()

    def make_row(self, tid, name):
        selected = (tid == self.sel)
        bgr = SELBG if selected else ROWBG
        fr = tk.Frame(self.lrows, bg=bgr, cursor="hand2", highlightthickness=0)
        fr.grid_columnconfigure(0, minsize=GAME_COL_W, weight=0)
        for c in range(1, 7):
            fr.grid_columnconfigure(c, minsize=KIND_COL_W, weight=0)
        fr.grid_columnconfigure(7, weight=1)
        nl = tk.Label(fr, text=name, bg=bgr, fg=TEXT, font=("Microsoft YaHei UI", 9, "bold"),
                      anchor="nw", justify="left", wraplength=GAME_COL_W - 14)
        nl.grid(row=0, column=0, sticky="nsew", padx=(8, 2), pady=4)
        self.row_name_labels[tid] = nl
        widgets = [fr, nl]
        ks = set(self.existing.get(tid, []))
        for i, k in enumerate(KIND_ORDER, start=1):
            cell = tk.Frame(fr, bg=bgr, height=54)
            cell.grid(row=0, column=i, sticky="nsew", padx=2, pady=2)
            cell.grid_propagate(False)
            if k in ks:
                tl = tk.Label(cell, bg=CARD, fg=MUTED, font=("Segoe UI", 7), text="…")
                tl.pack(expand=True, fill="both")
                self.row_thumb_labels.setdefault((tid, k), []).append(tl)
                cached = self.thumb_photos.get((tid, k))
                if cached:
                    ph = cached[0]
                    tl.config(image=ph, text="", width=ph.width(), height=ph.height())
                else:
                    self.queue_thumb(tid, k)
            else:
                tl = tk.Label(cell, bg=bgr, text="", font=("Segoe UI", 7))
                tl.pack(expand=True)
            widgets += [cell, tl]
        click = lambda e, t=tid: self.select_tid(t)
        for w in widgets:
            w.bind("<Button-1>", click)
            self._wheel_bind(w, self._wheel_list)
        return fr

    def update_row(self, tid):
        idx = self.visible_index.get(tid)
        if idx is None:
            return
        old = self.row_frames.get(tid)
        if old is None or not old.winfo_exists():
            return
        for k in KIND_ORDER:
            self.row_thumb_labels.pop((tid, k), None)
        fr = self.make_row(tid, self.visible[idx][1])
        self.row_frames[tid] = fr
        fr.pack(before=old, fill="x", padx=0, pady=1)
        old.destroy()

    def paint_row(self, tid, selected):
        fr = self.row_frames.get(tid)
        if fr is None or not fr.winfo_exists():
            return
        bg = SELBG if selected else ROWBG
        try:
            fr.config(bg=bg)
        except Exception:
            pass
        nl = self.row_name_labels.get(tid)
        if nl is not None and nl.winfo_exists():
            nl.config(bg=bg)
        for cell in fr.winfo_children():
            if cell is nl:
                continue
            try:
                cell.config(bg=bg)
            except Exception:
                pass
            for lb in cell.winfo_children():
                try:
                    has_img = bool(str(lb.cget("image")))
                    lb.config(bg=(CARD if has_img else bg))
                except Exception:
                    pass

    def queue_thumb(self, tid, k, selected=False):
        key = (tid, k)
        m = self.m
        if m is None or key in self.thumb_photos:
            return
        ticket = self.thumb_pending.get(key)
        if ticket is None:
            ticket = self.thumb_pending[key] = threading.Lock()
        elif not selected or ticket.locked():
            return
        # Promote a selected game ahead of queued rows. Only one worker can
        # claim its ticket, even when both the list and detail strip need it.
        self.thumb_serial += 1
        self.thumb_workq.put((0 if selected else 1, self.thumb_serial, m, key,
                             ticket, self.dest_file(tid, k), self.use_disk_thumbs))

    def _thumb_worker(self):
        while True:
            _, _, m, key, ticket, fn, use_disk = self.thumb_workq.get()
            if m is not self.m or self.thumb_pending.get(key) is not ticket or not ticket.acquire(False):
                continue
            tid, k = key
            p = local_thumb_path(tid, k, fn)
            im = None
            if use_disk and os.path.isfile(p):
                try:
                    with Image.open(p) as cached:
                        cached.thumbnail(STRIP_THUMB, Image.Resampling.LANCZOS)
                        im = cached.convert('RGBA')
                except (OSError, ValueError, Image.DecompressionBombError):
                    pass
            try:
                if im is None:
                    data = m.read_thumb('config/SwitchU/steamgriddb/%s/%s' % (tid, fn), 200)
                    if not data:
                        raise OSError('No preview')
                    with Image.open(io.BytesIO(data)) as source:
                        source.thumbnail(STRIP_THUMB, Image.Resampling.LANCZOS)
                        im = source.convert('RGBA')
                    try:
                        os.makedirs(THUMB_DIR, exist_ok=True)
                        if self.thumb_pending.get(key) is ticket and m is self.m:
                            im.save(p)
                    except OSError:
                        pass  # Read-only install folder: still display the preview.
                small = im.copy()
                small.thumbnail(LIST_THUMB, Image.Resampling.LANCZOS)
                self.thumbq.put(('preview', m, key, ticket, small, im))
            except Exception:
                self.thumbq.put(('preview', m, key, ticket, None, None))

    @staticmethod
    def _display_preview(label, photo):
        label.image = photo
        if photo is None:
            label.configure(image='', text='读取失败')
        else:
            label.configure(image=photo, text='', width=photo.width(), height=photo.height())

    def _finish_preview(self, m, key, ticket, small, im):
        if m is not self.m or self.thumb_pending.get(key) is not ticket:
            return
        del self.thumb_pending[key]
        photo = ImageTk.PhotoImage(small) if small is not None else None
        if photo is not None:
            self.thumb_photos[key] = (photo, im)
        for label in self.row_thumb_labels.get(key, []):
            if label.winfo_exists():
                self._display_preview(label, photo)
        label = self.strip_labels.get(key)
        if label is not None and label.winfo_exists():
            self._display_preview(label, ImageTk.PhotoImage(im) if im is not None else None)

    def select_tid(self, tid):
        if self.theme_mode:
            return
        if (self.sel or "GLOBAL") == tid and self.loaded_tid == tid:
            return
        idx = self.visible_index.get(tid)
        if idx is None:
            return
        old = self.sel
        self.sel, self.selname = self.visible[idx]
        if old:
            self.paint_row(old, False)
        self.paint_row(tid, True)
        self.gametitle.config(text=self.selname + "  ·  " + tid)
        self.update_badge()
        self.msg("已选游戏: " + self.selname)
        self.app_gen += 1
        gen = self.app_gen
        self.search_gen += 1
        self.art_gen += 1
        same_art = (self.art_tid == tid and self.gid)
        if not same_art:
            self.art_tid = None
            self.gid = 0
            self.gname = ""
            self.cands = []
            self.selcand = None
            self.pager.pack_forget()
            self.grid_urls = set()
            for w in self.gridf.winfo_children():
                w.destroy()
            self.art_labels = {}
            self.art_frames = {}
        self.show_current()
        m = self.m
        display_name = self.selname

        def prep():
            en, nm = self.english_name(tid, m)
            ks = self.existing_kinds(tid, m) if m is not None else []
            # Saved manual keyboard query wins; otherwise use the local NACP
            # English/display title (no online translation).
            saved_q = read_saved_search_query(m, tid)
            q = saved_q or en or display_name
            shown_en = en if (en and en != display_name) else (
                saved_q if (saved_q and saved_q != display_name) else "")

            def go():
                if gen != self.app_gen or (self.sel or "GLOBAL") != tid or m is not self.m:
                    return
                self.loaded_tid = tid
                if not same_art:
                    self.query.delete(0, "end")
                    self.query.insert(0, q)
                    self._query_edited = False
                    if shown_en:
                        self.gametitle.config(text=self.selname + "  (" + shown_en + ")")
                try:
                    changed = self.existing.get(tid, []) != ks
                    self.existing[tid] = ks
                    if changed:
                        self.update_row(tid)
                    self.show_current()
                    self.update_badge()
                except Exception:
                    pass
                if same_art:
                    return
                self.start_search(tid, gen)
            self.after(0, go)
        threading.Thread(target=prep, daemon=True).start()

    # ---- current artwork strip (always the 6 SwitchU categories) ----
    def show_current(self):
        self.strip_labels.clear()
        for w in self.curframe.winfo_children():
            w.destroy()
        tid = self.sel
        if not tid:
            return
        ks = set(self.existing.get(tid, []))
        tk.Label(self.curframe, text="当前已修改  %d/6" % len(ks), bg=BG, fg=MUTED,
                 font=("Microsoft YaHei UI", 9, "bold")).pack(anchor="w")
        row = tk.Frame(self.curframe, bg=BG)
        row.pack(fill="x", pady=(2, 0))
        for k in KIND_ORDER:
            modified = k in ks
            fr = tk.Frame(row, bg=CARD, highlightbackground=(ACC if modified else LINE), highlightthickness=1)
            fr.pack(side="left", padx=(0, 8))
            imgf = tk.Frame(fr, bg="#0a0e14", width=STRIP_THUMB[0] + 8, height=STRIP_THUMB[1] + 6)
            imgf.pack_propagate(False)
            imgf.pack(padx=3, pady=(3, 0))
            lb = tk.Label(imgf, bg="#0a0e14", fg=MUTED, font=("Microsoft YaHei UI", 8),
                          text=("加载中…" if modified else "未修改"), wraplength=STRIP_THUMB[0])
            lb.pack(expand=True)
            cap = tk.Label(fr, text=KIND_LABEL.get(k, k), bg=CARD, fg=(TEXT if modified else MUTED),
                           font=("Microsoft YaHei UI", 8, "bold" if modified else "normal"))
            cap.pack(padx=3, pady=(1, 3))
            if modified:
                key = (tid, k)
                self.strip_labels[key] = lb
                cached = self.thumb_photos.get(key)
                if cached:
                    self._display_preview(lb, ImageTk.PhotoImage(cached[1]))
                else:
                    self.queue_thumb(tid, k, selected=True)

    def pump_thumbs(self):
        try:
            for _ in range(16):
                item = self.thumbq.get_nowait()
                kind = item[0]
                if kind == "skipped":
                    url = item[1]
                    if url in self.grid_urls and url in self.art_labels:
                        self.downloads.put(url)
                    else:
                        self.fetching.discard(url)
                    continue
                if kind == "art":
                    _, url, im = item
                    self.fetching.discard(url)
                    if url not in self.grid_urls or url not in self.art_labels:
                        continue
                    self.pilcache[url] = im
                    while len(self.pilcache) > 96:
                        self.pilcache.pop(next(iter(self.pilcache)))
                    tile_w = getattr(self, "grid_tile_w", 236)
                    ph = self._make_photo(url, tile_w)
                    if ph is None:
                        disp = im.copy()
                        disp.thumbnail((max(80, int(tile_w)), max(90, int(tile_w * 1.2))))
                        ph = ImageTk.PhotoImage(disp)
                        self.photo[(url, int(tile_w))] = ph
                    for lb in list(self.art_labels.get(url, [])):
                        if lb.winfo_exists():
                            lb.config(image=ph, text="", width=ph.width(), height=ph.height())
                    if url in self.grid_urls:
                        self.grid_done = min(self.grid_total, self.grid_done + 1)
                        self.prog_det(self.grid_done, max(1, self.grid_total), "图片预览 %d/%d" % (self.grid_done, self.grid_total))
                        if self.grid_done >= self.grid_total:
                            self.prog_done("图片预览已全部加载")
                elif kind == "bad":
                    _, url = item
                    self.fetching.discard(url)
                    for lb in list(self.art_labels.get(url, [])):
                        if lb.winfo_exists():
                            try:
                                if not str(lb.cget("image")):
                                    lb.config(text="加载失败")
                            except Exception:
                                pass
                    if url in self.grid_urls:
                        self.grid_done = min(self.grid_total, self.grid_done + 1)
                        self.prog_det(self.grid_done, max(1, self.grid_total), "图片预览 %d/%d" % (self.grid_done, self.grid_total))
                        if self.grid_done >= self.grid_total:
                            self.prog_done("图片预览已加载完成（部分失败）")
                elif kind == "dmca":
                    _, url = item
                    self.fetching.discard(url)
                    self.dmca_thumb_urls.add(url)
                    if url in self.grid_urls:
                        self.grid_done = min(self.grid_total, self.grid_done + 1)
                    if self._dmca_retimer is None:
                        self._dmca_retimer = self.after(350, self._refilter_dmca)
                elif kind == "preview":
                    self._finish_preview(*item[1:])
        except queue.Empty:
            pass
        except Exception:
            pass
        self.after(25, self.pump_thumbs)

    # ---- kinds / search / candidates ----
    def is_theme_kind(self, k=None):
        return (k if k is not None else self.kind) in THEME_FILES

    def toggle_theme_mode(self):
        self.art_gen += 1
        self.search_gen += 1
        self.app_gen += 1
        self.loaded_tid = None
        self.theme_mode = not self.theme_mode
        if self.theme_mode:
            self.sel = None
            self._prev_kind = self.kind if self.kind in KIND_LABEL else "icon"
            self.curframe.pack_forget()
            self.kinds_frame.pack_forget()
            self.matchbox.pack_forget()
            self.themeframe.pack(fill="x", padx=18, pady=(4, 8), after=self.gametitle.master)
            self.gametitle.config(text="壁纸与锁屏（直接搜索游戏名，无需选择游戏）")
            self.badge.config(text="")
            self.set_kind(THEME_SLOTS[0][1], False)
        else:
            self.themeframe.pack_forget()
            self.curframe.pack(fill="x", padx=18, pady=(2, 4), after=self.gametitle.master)
            self.kinds_frame.pack(fill="x", padx=18, pady=(4, 8), after=self.curframe)
            self.matchbox.pack(side="left", padx=4)
            self.gametitle.config(text="请选择游戏")
            self.set_kind(self._prev_kind, False)
        self.cands = []
        self.selcand = None
        if hasattr(self, "pager"):
            self.pager.pack_forget()
            self.grid_urls = set()
        for w in self.gridf.winfo_children():
            w.destroy()
        self.art_labels = {}
        self.art_frames = {}
        self.msg("壁纸 / 锁屏模式：输入游戏名搜索" if self.theme_mode else "已返回游戏图片模式")
        self.prog_idle()

    def set_kind(self, k, reload=True):
        self.kind = k
        for kk, b in self.kindbtns.items():
            b.base_bg = ACC if kk == k else CARD
            b.configure(bg=b.base_bg, fg="#06241e" if kk == k else TEXT)
        if k in KIND_LABEL:
            try:
                self.tokind.set(KIND_LABEL[k])
            except Exception:
                pass
        if self.is_theme_kind(k):
            for kk, b in self.themebtns.items():
                b.base_bg = ACC if kk == k else CARD2
                b.configure(bg=b.base_bg, fg="#06241e" if kk == k else TEXT)
        if reload and self.gid and self.art_tid == (self.sel or "GLOBAL"):
            self.load_art(self.gid, self.gname)

    def sdgb_key(self):
        k = self.key.get().strip()
        if not k:
            raise Exception("请填写 SteamGridDB API Key")
        return k

    def _save_manual_query(self, tid=None, query=None):
        if not self.m:
            return
        tid = tid or self.sel
        if not tid or tid == "GLOBAL":
            return
        q = (query if query is not None else self.query.get()).strip()
        if not q:
            return
        m = self.m
        threading.Thread(target=lambda: save_search_query(m, tid, q), daemon=True).start()

    def _save_manual_query_on_blur(self, event=None):
        if not getattr(self, "_query_edited", False):
            return
        self._save_manual_query()
        self._query_edited = False

    def search(self):
        if not self.m:
            self.err("请先连接 Switch")
            return
        if not self.sel and not self.is_theme_kind():
            self.msg("请先选择游戏")
            return
        tid = self.sel or "GLOBAL"
        if tid != "GLOBAL":
            self._save_manual_query(tid)
            self._query_edited = False
        self.app_gen += 1
        gen = self.app_gen
        self.start_search(tid, gen)

    def start_search(self, tid, gen):
        q = self.query.get().strip()
        if not q:
            return
        key = self.key.get().strip()
        if not key:
            self.err("请填写 SteamGridDB API Key")
            return
        self.search_gen += 1
        sg = self.search_gen
        self.msg("搜索 SteamGridDB...")
        self.prog_busy("正在搜索 SteamGridDB...")

        def work():
            try:
                data = getjson(API + "/search/autocomplete/" + urllib.parse.quote(q), key).get("data") or []
            except Exception as e:
                def fail(e=e):
                    if sg == self.search_gen and gen == self.app_gen and (self.sel or "GLOBAL") == tid:
                        self.err("搜索失败: " + str(e)[:80])
                        self.prog_idle()
                self.after(0, fail)
                return

            def go():
                if sg != self.search_gen or gen != self.app_gen or (self.sel or "GLOBAL") != tid:
                    return
                self.show_matches(data, gen, key)
            self.after(0, go)
        threading.Thread(target=work, daemon=True).start()

    def show_matches(self, data, gen=None, key=None):
        self.matchlist = [(g.get("name", ""), g.get("id")) for g in data if g.get("id")]
        self.matchbox["values"] = [x[0] for x in self.matchlist]
        if self.matchlist:
            self.matchbox.current(0)
            self.load_art(self.matchlist[0][1], self.matchlist[0][0], key)
        else:
            self.err("没有匹配游戏")
            self.prog_idle()

    def pick_match(self, e):
        i = self.matchbox.current()
        if 0 <= i < len(self.matchlist):
            self.cands = []
            self.selcand = None
            self.pager.pack_forget()
            self.grid_urls = set()
            for w in self.gridf.winfo_children():
                w.destroy()
            self.art_labels = {}
            self.art_frames = {}
            self.prog_busy("正在加载图片...")
            self.load_art(self.matchlist[i][1], self.matchlist[i][0])

    def load_art(self, gid, gname, key=None):
        if key is None:
            key = self.key.get().strip()
        if not key:
            self.err("请填写 SteamGridDB API Key")
            return
        tid = self.sel or "GLOBAL"
        kind = self.kind
        fkind = None if (kind == "custom" or kind in THEME_FILES) else kind
        self.gid = gid
        self.gname = gname
        self.art_tid = tid
        self.art_gen += 1
        ag = self.art_gen
        cached = self.cands_cache.get((tid, kind, gid))
        if cached is not None:
            if ag == self.art_gen and (self.sel or "GLOBAL") == tid:
                self.show_art(cached)
            return
        self.msg("正在加载全部图片...")
        self.prog_busy("正在获取图片列表...")
        self.cands = []
        self.selcand = None
        if hasattr(self, "pager"):
            self.pager.pack_forget()
            self.grid_urls = set()
        for w in self.gridf.winfo_children():
            w.destroy()
        self.art_labels = {}
        self.art_frames = {}

        def work():
            try:
                def fetch(ep):
                    # SteamGridDB returns max 50 per page (0-based page). Pull every
                    # page (static + animated) so results match the website gallery.
                    out = []
                    page = 0
                    while page < 40:
                        if ag != self.art_gen: return []
                        j = getjson(API + "/" + ep + "/game/%d?nsfw=false&humor=false&types=static,animated&page=%d" % (gid, page), key)
                        arr = j.get("data") or []
                        if not arr:
                            break
                        out += arr
                        total = int(j.get("total") or 0)
                        limit = int(j.get("limit") or 50)
                        if (total and len(out) >= total) or len(arr) < limit:
                            break
                        page += 1
                    return out
                if fkind is None:
                    # 自定义：展示网站上所有类别的图片（头图/标志/图标/封面），不做任何比例或尺寸过滤
                    raw = fetch("heroes") + fetch("logos") + fetch("icons") + fetch("grids")
                else:
                    raw = {"hero": lambda: fetch("heroes"), "wideHero": lambda: fetch("heroes"),
                           "logo": lambda: fetch("logos"),
                           "icon": lambda: fetch("icons") + fetch("grids")}.get(fkind, lambda: fetch("grids"))()
                ymap = {"poster": lambda w, h: h > w, "gridWide": lambda w, h: w > h,
                        "gridSquare": lambda w, h: w == h, "icon": lambda w, h: (w == 0 or h == 0 or w == h)}
                cands = []
                seen = set()
                for im in raw:
                    if not isinstance(im, dict) or not im.get("url"):
                        continue
                    w = int(im.get("width", 0) or 0)
                    h = int(im.get("height", 0) or 0)
                    f = ymap.get(fkind) if fkind else None
                    if f and w and h and not f(w, h):
                        continue
                    if im["url"] in seen:
                        continue
                    seen.add(im["url"])
                    cands.append((im.get("id", 0), im["url"], im.get("thumb") or im["url"], w, h))
            except Exception as e:
                def fail(e=e):
                    if ag == self.art_gen and (self.sel or "GLOBAL") == tid:
                        self.err("加载失败: " + str(e)[:80])
                        self.prog_idle()
                self.after(0, fail)
                return

            def go():
                if ag != self.art_gen or (self.sel or "GLOBAL") != tid or self.kind != kind:
                    return
                self.cands_cache[(tid, kind, gid)] = cands
                self.show_art(cands)
            self.after(0, go)
        threading.Thread(target=work, daemon=True).start()

    def _refilter_dmca(self):
        self._dmca_retimer = None
        if not self.cands:
            return
        keep = [c for c in self.cands if (c[2] or c[1]) not in self.dmca_thumb_urls]
        if len(keep) != len(self.cands):
            self.show_art(keep, refit=True)

    def turn_page(self, delta):
        if not self.cands: return
        self.page_index += delta
        self.selcand = None
        self.canvas.yview_moveto(0)
        self.show_art(self.cands, refit=True)

    def download_worker(self):
        while True:
            u = self.downloads.get()
            if u is None:
                return
            if u not in self.grid_urls:
                self.thumbq.put(("skipped", u))
                continue
            ok = False
            for attempt in range(3):
                try:
                    if attempt == 2:
                        b = getbytes(u, 25)
                    else:
                        b = getbytes_fast(u, 25)
                    im = Image.open(io.BytesIO(b)).convert("RGBA")
                    if is_dmca_placeholder(im):
                        self.thumbq.put(("dmca", u))
                    else:
                        im.thumbnail((640, 420))
                        self.thumbq.put(("art", u, im))
                    ok = True
                    break
                except Exception:
                    try:
                        c = getattr(_tls_local, "conn", None)
                        if c is not None:
                            c.close()
                    except Exception:
                        pass
                    _tls_local.conn = None
                    time.sleep(0.15 * (attempt + 1))
            if not ok:
                self.thumbq.put(("bad", u))

    def show_art(self, cands, refit=False):
        cands = [c for c in cands if (c[2] or c[1]) not in self.dmca_thumb_urls]
        self.cands = cands
        if not refit:
            self.page_index = 0
        pages = max(1, (len(cands)+self.page_limit-1)//self.page_limit)
        self.page_index = min(pages-1, max(0, self.page_index))
        start = self.page_index * self.page_limit
        cands = self.cands[start:start+self.page_limit]
        self.selected_frame = None
        if pages > 1:
            self.pager.pack(side="bottom",fill="x",padx=18,pady=6,before=self.gallery_wrap)
            self.page_label.config(text=f"第 {self.page_index+1} / {pages} 页   ·   {len(self.cands)} 张")
            self.page_prev.config(state="normal" if start else "disabled")
            self.page_next.config(state="normal" if self.page_index+1<pages else "disabled")
        else:
            self.pager.pack_forget()
        if not refit:
            self.selcand = None
        for w in self.gridf.winfo_children():
            w.destroy()
        self.art_labels = {}
        self.art_frames = {}
        if not refit:
            self.canvas.yview_moveto(0)
        self.photo.clear()
        self.msg("共 %d 张图片" % len(self.cands))
        cols, tile_w = self._grid_layout(self.canvas.winfo_width())
        self.grid_layout = (cols, tile_w)
        self.grid_tile_w = tile_w
        self.grid_cols = cols
        for c in range(8):
            try:
                self.gridf.grid_columnconfigure(c, weight=(1 if c < cols else 0))
            except Exception:
                pass
        self.grid_urls = {(thumb or url) for (_, url, thumb, _, _) in cands}
        self.grid_total = len(self.grid_urls)
        resolved = set()
        for i, (cid, url, thumb, w, h) in enumerate(cands):
            purl = thumb or url
            fr = tk.Frame(self.gridf, bg=CARD, highlightbackground=LINE, highlightthickness=1)
            fr.grid(row=i // cols, column=i % cols, padx=6, pady=6, sticky="nsew")
            self.art_frames[i] = fr
            if self.selcand == cands[i]:
                self.selected_frame = fr
                fr.config(highlightbackground=ACC)
            ln = tk.Label(fr, bg=BG, fg=MUTED, text="加载中...", font=("Microsoft YaHei UI", 9),
                          width=22, height=7)
            ln.pack(padx=5, pady=(5, 3))
            cp = tk.Label(fr, text="%d×%d" % (w, h), bg=CARD, fg=MUTED, font=("Segoe UI", 8))
            cp.pack(pady=(0, 4))
            for wd in (fr, ln, cp):
                wd.bind("<Button-1>", lambda e, idx=start+i, f=fr: self.sel_art(idx, f))
                self._wheel_bind(wd, self._wheel_grid)
            self.art_labels.setdefault(purl, []).append(ln)
            ph = self._make_photo(purl, tile_w) if purl in self.pilcache else None
            if ph is not None:
                ln.config(image=ph, text="", width=ph.width(), height=ph.height())
                resolved.add(purl)
            elif purl in self.pilcache:
                resolved.add(purl)
            elif purl not in self.fetching:
                self.fetching.add(purl)

                self.downloads.put(purl)
        if not self.download_started and not self.downloads.empty():
            self.download_started = True
            for _ in range(6):
                threading.Thread(target=self.download_worker, daemon=True).start()
        self.grid_done = len(resolved)
        if self.grid_total > 0:
            self.prog_det(self.grid_done, self.grid_total, "图片预览 %d/%d" % (self.grid_done, self.grid_total))
            if self.grid_done >= self.grid_total:
                self.prog_done("图片预览已全部加载")
        else:
            self.prog_idle()

    def sel_art(self, i, fr):
        self.selcand = self.cands[i]
        if self.selected_frame is not None and self.selected_frame.winfo_exists():
            self.selected_frame.config(highlightbackground=LINE)
        self.selected_frame = fr
        fr.config(highlightbackground=ACC)
        self.msg("已选第 %d 张" % (i + 1))

    def apply_sel(self):
        if self.kind == "custom":
            self.apply_other()
            return
        self.apply_kind(self.kind)

    def apply_other(self):
        label = self.tokind.get()
        target = next((k for l, k in KINDS if l == label), None)
        if target is None:
            return
        if target == self.kind:
            self.msg("目标类别与当前类别相同")
            return
        self.apply_kind(target)

    def invalidate_thumb(self, tid, kind):
        key = (tid, kind)
        self.thumb_photos.pop(key, None)
        self.thumb_pending.pop(key, None)
        try:
            fn = self.dest_file(tid, kind)
            os.remove(local_thumb_path(tid, kind, fn))
        except Exception:
            pass

    def apply_kind(self, target):
        if self.optimizing: return
        is_global = target in THEME_FILES or target in ("wallpaper", "lockscreen")
        if not self.m or not self.selcand or (not self.sel and not is_global):
            self.msg("先连接并选择游戏和图片")
            return
        m = self.m
        tid = self.sel or "GLOBAL"
        if getattr(self, "_query_edited", False):
            self._save_manual_query(tid)
            self._query_edited = False
        title = self.selname
        cand = self.selcand
        gid = self.gid
        gname = self.gname
        query = self.query.get().strip()
        lbl = kind_label(target)
        cols, rows = self.game_size(tid)
        self.msg("正在应用为 " + lbl + "...")
        self.prog_busy("正在应用图片为 " + lbl + "...")
        # 已修改列表可能在应用后变化，先更新本地状态
        self.art_writes += 1
        def work():
            try:
                cid, url, thumb, w, h = cand
                apply_art(m, tid, title, target, url=url, gid=gid, gname=gname, cid=cid, query=query,
                          cols=cols, rows=rows)
            except Exception as e:
                def fail(e=e):
                    if m is self.m:
                        self.err("应用失败: " + str(e)[:80])
                        self.prog_idle()
                self.after(0, fail)
                return

            finally:
                self.art_writes -= 1

            def ok():
                if m is not self.m:
                    return
                if target in THEME_FILES or target in ("wallpaper", "lockscreen"):
                    self.msg("已应用为 " + lbl + "，已生效")
                    self.prog_done("已应用：" + lbl)
                    return
                self.invalidate_thumb(tid, target)
                if target not in self.existing.get(tid, []):
                    self.existing.setdefault(tid, [])
                    self.existing[tid] = [k for k in KIND_ORDER if k in set(self.existing[tid] + [target])]
                    self.update_row(tid)
                self.msg("已应用为 " + lbl + "，已生效")
                self.prog_done("已应用：" + lbl)
                self.refresh_tid(tid)
                if target != self.kind:
                    self.set_kind(target, True)
            self.after(0, ok)
        threading.Thread(target=work, daemon=True).start()

    def delete_icon(self):
        if self.optimizing: return
        if not self.m:
            self.msg("请先连接 Switch")
            return
        kind = self.kind
        is_theme = self.is_theme_kind(kind) or kind in ("wallpaper", "lockscreen")
        if not is_theme and not self.sel:
            self.msg("先连接并选择游戏")
            return
        label = kind_label(kind)
        if not messagebox.askyesno("删除当前类别", "删除当前选中的「%s」图片？" % label):
            return
        m = self.m
        tid = self.sel or "GLOBAL"
        title = self.selname if not is_theme else ""
        cols, rows = self.game_size(tid) if not is_theme and tid != "GLOBAL" else (1, 1)
        self.msg("正在删除「%s」..." % label)
        self.prog_busy("正在删除 " + label + "...")

        self.art_writes += 1
        def work():
            try:
                delete_artwork_category(m, tid, title, kind, cols, rows)
            except Exception as e:
                def fail(e=e):
                    if m is self.m:
                        self.err("删除失败: " + str(e)[:80])
                        self.prog_idle()
                self.after(0, fail)
                return

            finally:
                self.art_writes -= 1

            def ok():
                if m is not self.m:
                    return
                if not is_theme and tid != "GLOBAL":
                    try:
                        self.invalidate_thumb(tid, kind)
                    except Exception:
                        pass
                    ks = [k for k in self.existing.get(tid, []) if k != kind]
                    self.existing[tid] = ks
                    self.update_row(tid)
                    self.show_current()
                    self.update_badge()
                    self.refresh_tid(tid)
                self.msg("已删除「%s」" % label)
                self.prog_done("已删除：" + label)
            self.after(0, ok)
        threading.Thread(target=work, daemon=True).start()

    def apply_local(self):
        if self.optimizing: return
        if not self.m or not self.sel:
            self.msg("先连接并选择游戏")
            return
        p = filedialog.askopenfilename(filetypes=[("图片", "*.png *.jpg *.jpeg *.webp *.ico")])
        if not p:
            return
        try:
            data = open(p, "rb").read()
        except Exception as e:
            messagebox.showerror("失败", str(e))
            return
        label = self.tokind.get()
        target = self.kind if (self.kind in THEME_FILES or self.kind in ("wallpaper", "lockscreen")) else next((k for l, k in KINDS if l == label), self.kind)
        m = self.m
        tid = self.sel or "GLOBAL"
        if getattr(self, "_query_edited", False):
            self._save_manual_query(tid)
            self._query_edited = False
        title = self.selname
        cols, rows = self.game_size(tid)
        self.msg("正在应用本地图片为 " + label + "...")
        self.prog_busy("正在应用本地图片为 " + label + "...")

        query = self.query.get().strip()

        self.art_writes += 1
        def work():
            try:
                apply_art(m, tid, title, target, raw=data, cols=cols, rows=rows, query=query)
            except Exception as e:
                def fail(e=e):
                    if m is self.m:
                        self.err("应用失败: " + str(e)[:80])
                        self.prog_idle()
                self.after(0, fail)
                return

            finally:
                self.art_writes -= 1

            def ok():
                if m is not self.m:
                    return
                if target in THEME_FILES or target in ("wallpaper", "lockscreen"):
                    self.msg("本地图片已应用为 " + label)
                    self.prog_done("已应用：" + label)
                    return
                self.invalidate_thumb(tid, target)
                if target not in self.existing.get(tid, []):
                    self.existing[tid] = [k for k in KIND_ORDER if k in set(self.existing.get(tid, []) + [target])]
                    self.update_row(tid)
                self.msg("本地图片已应用为 " + label)
                self.prog_done("已应用本地图片：" + label)
                self.refresh_tid(tid)
                if target != self.kind:
                    self.set_kind(target, True)
            self.after(0, ok)
        threading.Thread(target=work, daemon=True).start()

    def on_close(self):
        self.save_cfg()
        self.stop_backend()
        self.destroy()


if __name__ == "__main__":
    a = App()
    a.protocol("WM_DELETE_WINDOW", a.on_close)
    a.mainloop()
