# -*- coding: utf-8 -*-
# Copyright 2010-2021, Google Inc.
# All rights reserved.
#
# Redistribution and use in source and binary forms, with or without
# modification, are permitted provided that the following conditions are
# met:
#
#     * Redistributions of source code must retain the above copyright
# notice, this list of conditions and the following disclaimer.
#     * Redistributions in binary form must reproduce the above
# copyright notice, this list of conditions and the following disclaimer
# in the documentation and/or other materials provided with the
# distribution.
#     * Neither the name of Google Inc. nor the names of its
# contributors may be used to endorse or promote products derived from
# this software without specific prior written permission.
#
# THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
# "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
# LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
# A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
# OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
# SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
# LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
# DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
# THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
# (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
# OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

"""Runs wix.exe to build the installer."""

import argparse
import os
import pathlib
import subprocess

from build_tools import mozc_version
from build_tools import vs_util


def exec_command(args: list[str], cwd: str) -> None:
  """Runs the given command then returns the output.

  Args:
    args: The command to be executed.
    cwd: The current working directory.

  Raises:
    ChildProcessError: When the given command cannot be executed.
  """
  process = subprocess.Popen(
      args,
      stdout=subprocess.PIPE,
      stderr=subprocess.PIPE,
      shell=False,
      text=True,
      encoding='utf-8',
      cwd=cwd)
  stdout, stderr = process.communicate()
  exitcode = process.wait()

  if exitcode != 0:
    command = ' '.join(args)
    msgs = ['Failed to execute command:', '', command, '', f'cwd={cwd}']
    if stdout:
      msgs += ['-----stdout-----', stdout]
    if stderr:
      msgs += ['-----stderr-----', stderr]
    raise ChildProcessError('\n'.join(msgs))


def find_redist_dir(args) -> pathlib.Path:
  if args.crt_redist_dir:
    return pathlib.Path(args.crt_redist_dir).resolve()
  vcvarsall_hint = None
  if args.vs_install_dir:
    vcvarsall_hint = str(
        pathlib.Path(args.vs_install_dir).joinpath(
            'Auxiliary', 'Build', 'vcvarsall.bat'
        )
    )

  # 'VCTOOLSREDISTDIR' environment variable is the same among x86, x64 and arm64
  # architectures, so just using 'x64' should be fine here.
  vs_env = vs_util.get_vs_env_vars('x64', vcvarsall_hint)
  redist_root = pathlib.Path(vs_env['VCTOOLSREDISTDIR']).resolve()

  # The CRT redist subfolder is named after the platform toolset, not the
  # MSVC compiler version: VS 2022 ships 'Microsoft.VC143.CRT' (toolset v143,
  # MSVC 14.3x/14.4x) while VS 2026 ships 'Microsoft.VC145.CRT' (toolset
  # v145, MSVC 14.50+). v144 was skipped. Pick the subfolder by reading the
  # MSVC compiler minor version that vcvarsall.bat exports as
  # 'VCTOOLSVERSION'.
  vc_tools_minor = int(vs_env['VCTOOLSVERSION'].split('.')[1])
  crt_subdir = (
      'Microsoft.VC145.CRT' if vc_tools_minor >= 50 else 'Microsoft.VC143.CRT'
  )
  return redist_root / args.arch / crt_subdir


def run_wix4(args) -> None:
  """Build the MSI with WiX on Windows or with Windows dotnet under Wine."""
  redist_64bit = find_redist_dir(args)
  version_file = pathlib.Path(args.version_file).resolve()
  version = mozc_version.MozcVersion(version_file)
  credit_file = pathlib.Path(args.credit_file).resolve()
  document_dir = credit_file.parent
  qt_dir = pathlib.Path(args.qt_core_dll).parent.parent.resolve()
  icon_path = pathlib.Path(args.icon_path).resolve()
  mozc_tip32 = pathlib.Path(args.mozc_tip32).resolve()
  mozc_tip64 = pathlib.Path(args.mozc_tip64).resolve()
  mozc_broker = pathlib.Path(args.mozc_broker).resolve()
  mozc_server = pathlib.Path(args.mozc_server).resolve()
  mozc_cache_service = pathlib.Path(args.mozc_cache_service).resolve()
  mozc_renderer = pathlib.Path(args.mozc_renderer).resolve()
  mozc_tool = pathlib.Path(args.mozc_tool).resolve()
  custom_action = pathlib.Path(args.custom_action).resolve()
  wix_path = pathlib.Path(args.wix_path).resolve()

  branding = args.branding
  upgrade_code = ''
  omaha_guid = ''
  omaha_client_key = ''
  omaha_clientstate_key = ''
  if branding == 'GoogleJapaneseInput':
    upgrade_code = 'C1A818AF-6EC9-49EF-ADCF-35A40475D156'
    omaha_guid = 'DDCCD2A9-025E-4142-BCEB-F467B88CF830'
    omaha_client_key = f'Software\\Google\\Update\\Clients\\{{{omaha_guid}}}'
    omaha_clientstate_key = (
        f'Software\\Google\\Update\\ClientState\\{{{omaha_guid}}}'
    )
  elif branding == 'Mozc':
    upgrade_code = 'B1069423-05A3-49B0-B730-AE637C539553'

  omaha_channel_type = 'dev' if version.IsDevChannel() else 'stable'
  vs_configuration_name = 'Debug' if args.debug_build else 'Release'

  # Wine's cabinet implementation has no LZX support, so WiX silently stores
  # every payload file when the 'high' default is requested and the MSI grows
  # to the full uncompressed size. MSZIP is the strongest compression Wine
  # supports and is a standard MSI cabinet format.
  compression_level = args.msi_compression_level or (
      'mszip' if args.wine_dotnet else ''
  )
  compression_define = (
      ['-define', f'MsiCompressionLevel={compression_level}']
      if compression_level else []
  )

  commands = [
      f'{wix_path}',
      'build',
      '-nologo',
      '-arch', args.arch,
      '-define', f'MozcVersion={version.GetVersionString()}',
      '-define', f'UpgradeCode={upgrade_code}',
      '-define', f'OmahaGuid={omaha_guid}',
      '-define', f'OmahaClientKey={omaha_client_key}',
      '-define', f'OmahaClientStateKey={omaha_clientstate_key}',
      '-define', f'OmahaChannelType={omaha_channel_type}',
      '-define', f'VSConfigurationName={vs_configuration_name}',
      '-define', f'ReleaseRedistCrt64Dir={redist_64bit}',
      '-define', f'AddRemoveProgramIconPath={icon_path}',
      '-define', f'MozcTIP32Path={mozc_tip32}',
      '-define', f'MozcTIP64Path={mozc_tip64}',
      '-define', f'MozcBroker64Path={mozc_broker}',
      '-define', f'MozcServer64Path={mozc_server}',
      '-define', f'MozcCacheService64Path={mozc_cache_service}',
      '-define', f'MozcRenderer64Path={mozc_renderer}',
      '-define', f'MozcToolPath={mozc_tool}',
      '-define', f'CustomActions64Path={custom_action}',
      '-define', f'DocumentsDir={document_dir}',
      '-define', f'QtDir={qt_dir}',
      '-define', 'QtVer=6',
      *compression_define,
      '-out', args.output,
      '-src', args.wxs_path,
  ]
  if branding == 'Mozc':
    # Korean prediction loads kPredictionModel directly from the TIP image.
    # Validate the full payload in each DLL WiX is about to package.
    prediction_bundle = pathlib.Path(args.prediction_bundle).read_bytes()
    tips = [mozc_tip32, mozc_tip64]
    if (args.enable_win_universal_installer and args.mozc_tip64arm
        and args.mozc_tip64x):
      tips.extend([pathlib.Path(args.mozc_tip64arm),
                   pathlib.Path(args.mozc_tip64x)])
    for tip in tips:
      if not prediction_bundle or prediction_bundle not in tip.read_bytes():
        raise ValueError(f'{tip} is missing the Korean prediction bundle')
    commands += [
        '-define', f'HanjaDataPath={pathlib.Path(args.hanja_data).resolve()}',
        '-define', f'SymbolDataPath={pathlib.Path(args.symbol_data).resolve()}',
        '-define', f'HanjaNoticePath={pathlib.Path(args.hanja_notice).resolve()}',
        '-define', f'ContextNoticePath={pathlib.Path(args.context_notice).resolve()}',
        '-define', f'UnicodeNoticePath={pathlib.Path(args.unicode_notice).resolve()}',
    ]
  if args.mozc_tip64arm and args.mozc_tip64x:
    mozc_tip64arm = pathlib.Path(args.mozc_tip64arm).resolve()
    mozc_tip64x = pathlib.Path(args.mozc_tip64x).resolve()
    commands += [
        '-define', f'MozcTIP64ArmPath={mozc_tip64arm}',
        '-define', f'MozcTIP64XPath={mozc_tip64x}',
    ]
    if args.enable_win_universal_installer:
      commands += ['-define', 'MozcUniversalInstaller=Yes']
  if args.wine_dotnet:
    # Wine's default Z: drive maps the Linux filesystem.
    def windows_path(path) -> str:
      return 'Z:' + pathlib.Path(path).resolve().as_posix()

    for index, argument in enumerate(commands[:-1]):
      if argument in ('-out', '-src'):
        commands[index + 1] = windows_path(commands[index + 1])
      elif argument == '-define':
        key, value = commands[index + 1].split('=', 1)
        if value.startswith('/'):
          commands[index + 1] = f'{key}={windows_path(value)}'
    commands = [
        'wine', args.wine_dotnet, windows_path(wix_path), *commands[1:]
    ]
  exec_command(commands, cwd=os.getcwd())


def main():
  parser = argparse.ArgumentParser()
  parser.add_argument('--output', type=str)
  parser.add_argument('--version_file', type=str)
  parser.add_argument('--mozc_tool', type=str)
  parser.add_argument('--mozc_renderer', type=str)
  parser.add_argument('--mozc_server', type=str)
  parser.add_argument('--mozc_broker', type=str)
  parser.add_argument('--mozc_cache_service', type=str)
  parser.add_argument('--mozc_tip32', type=str)
  parser.add_argument('--mozc_tip64', type=str)
  parser.add_argument('--mozc_tip64arm', type=str)
  parser.add_argument('--mozc_tip64x', type=str)
  parser.add_argument('--custom_action', type=str)
  parser.add_argument('--icon_path', type=str)
  parser.add_argument('--credit_file', type=str)
  parser.add_argument('--hanja_data', type=str)
  parser.add_argument('--symbol_data', type=str)
  parser.add_argument('--hanja_notice', type=str)
  parser.add_argument('--context_notice', type=str)
  parser.add_argument('--unicode_notice', type=str)
  parser.add_argument('--prediction_bundle', type=str)
  parser.add_argument('--qt_core_dll', type=str)
  parser.add_argument('--wxs_path', type=str)
  parser.add_argument('--wix_path', type=str)
  parser.add_argument('--wine_dotnet', type=str)
  parser.add_argument(
      '--msi_compression_level',
      type=str,
      default='',
      help='Media/@CompressionLevel override; defaults to mszip under Wine.',
  )
  parser.add_argument('--crt_redist_dir', type=str)
  parser.add_argument('--branding', type=str)
  parser.add_argument(
      '--debug_build', dest='debug_build', default=False, action='store_true'
  )
  parser.add_argument(
      '--arch',
      dest='arch',
      default='x64',
      choices=['x64', 'arm64'],
  )
  parser.add_argument(
      '--enable_win_universal_installer',
      dest='enable_win_universal_installer',
      default=False,
      action='store_true',
  )
  parser.add_argument(
      '--vs_install_dir',
      type=str,
      default='',
      help='Path to the Visual Studio VC directory (same as BAZEL_VC).',
  )

  args = parser.parse_args()

  run_wix4(args)


if __name__ == '__main__':
  main()
