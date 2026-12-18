"""Build the Windows online runtime from the bundled, pinned open-source sources."""
from contextlib import contextmanager
import hashlib
import json
import os
import re
import shutil
from pathlib import Path
import subprocess
import tempfile
import urllib.request
import zipfile

ROOT = Path(__file__).resolve().parents[1]
TOOLS = (
    ('cmake', '8c31aabdf2223a7bb5759209ada56a9a72c6a1c605c221f23967130d1989e171', 48623249,
     'https://github.com/Kitware/CMake/releases/download/v4.1.4/cmake-4.1.4-windows-x86_64.zip', 'cmake-4.1.4-windows-x86_64/bin/cmake.exe'),
    ('ninja', '07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65', 291570,
     'https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip', 'ninja.exe'),
)


def digest(path):
    with open(path, 'rb') as file:
        return hashlib.file_digest(file, 'sha256').hexdigest()


def unpack(archive, destination):
    destination = Path(destination).resolve()
    with zipfile.ZipFile(archive) as source:
        if sum(item.file_size for item in source.infolist()) > 512 * 1024 * 1024:
            raise ValueError('Online dependency archive exceeds the size limit')
        for item in source.infolist():
            target = (destination / item.filename).resolve()
            if not target.is_relative_to(destination) or item.filename.startswith(('/', '\\')):
                raise ValueError('Unsafe online dependency archive path')
            if (item.external_attr >> 16) & 0o170000 == 0o120000:
                raise ValueError('Online dependency archive contains a symlink')
        source.extractall(destination)


def archive_of(cache, spec):
    """The pinned archive in cache (size and SHA-256 checked): the copy the Builder's zip carries under tools/online-tools is
    taken first, so a build needs no network; the download is only the fallback for a folder that lacks it"""
    name, sha, size, url, executable = spec
    archive = cache / (name + '-' + sha[:12] + '.zip')
    cache.mkdir(parents=True, exist_ok=True)
    if archive.exists() and archive.stat().st_size == size and digest(archive) == sha:
        return archive
    bundled = ROOT / 'online-tools' / archive.name
    if bundled.is_file() and bundled.stat().st_size == size and digest(bundled) == sha:
        shutil.copyfile(bundled, archive)
        return archive
    print('Fetching pinned online build tool: ' + name, flush=True)
    request = urllib.request.Request(url, headers={'User-Agent': 'WondershotBuilder'})
    partial = archive.with_suffix('.part')
    with urllib.request.urlopen(request, timeout=60) as response, open(partial, 'wb') as output:
        count = 0
        while chunk := response.read(1024 * 1024):
            count += len(chunk)
            if count > size:
                raise ValueError('Online build tool exceeds its pinned size')
            output.write(chunk)
    if partial.stat().st_size != size or digest(partial) != sha:
        raise ValueError('Online build tool checksum mismatch: ' + name)
    partial.replace(archive)
    return archive


def tool(cache, spec):
    name, sha, size, url, executable = spec
    folder = cache / (name + '-' + sha[:12])
    archive = archive_of(cache, spec)
    if not (folder / executable).is_file():
        unpack(archive, folder)
    return folder / executable


def compiler_ids_known(build):
    """A valid online cache must have identified both compilers as Clang."""
    files = list((Path(build) / 'CMakeFiles').glob('*/CMakeCCompiler.cmake'))
    files += list((Path(build) / 'CMakeFiles').glob('*/CMakeCXXCompiler.cmake'))
    if len(files) != 2:
        return False
    for path in files:
        lang = 'CXX' if path.name == 'CMakeCXXCompiler.cmake' else 'C'
        if 'set(CMAKE_%s_COMPILER_ID "Clang")' % lang not in path.read_text(encoding='utf-8', errors='replace'):
            return False
    return True


def cmake_source_args(build, source, check_compiler=False):
    """CMake records an absolute source root and its own folder; a moved Builder or a moved game folder (its build
    workspace with it) must reconfigure."""
    cache = Path(build) / 'CMakeCache.txt'
    if not cache.is_file():
        return []
    lines = cache.read_text(encoding='utf-8', errors='replace').splitlines()

    def recorded(key):
        prefix = key + ':INTERNAL='
        return next((line[len(prefix):] for line in lines if line.startswith(prefix)), '')

    def here(previous, now):
        return os.path.normcase(os.path.realpath(previous)) == os.path.normcase(os.path.realpath(now))

    previous, folder = recorded('CMAKE_HOME_DIRECTORY'), recorded('CMAKE_CACHEFILE_DIR')
    same = previous and here(previous, source) and (not folder or here(folder, build))
    return [] if same and (not check_compiler or compiler_ids_known(build)) else ['--fresh']


class OnlineBuildError(Exception):
    pass


_DIRTY_MANIFEST = "ninja: error: manifest 'build.ninja' still dirty after "


def _cmake_run(command, environment):
    # Keep progress in the Builder log and retain the actual error for the popup.
    error = last_line = ''
    with subprocess.Popen(command, env=environment, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          encoding='utf-8', errors='replace') as process:
        for line in process.stdout:
            print(line, end='', flush=True)
            line = line.strip()
            if line:
                last_line = line
            if line.startswith(_DIRTY_MANIFEST):
                error = line
            elif not error.startswith(_DIRTY_MANIFEST) and ('error:' in line.lower() or line.startswith('CMake Error')):
                error = line
        status = process.wait()
    return status, error or last_line or f'exit code {status}'


def _build_runtime(configure, compile_runtime, source_args, environment, build=None):
    status, reason = _cmake_run(configure[:1] + source_args + configure[1:], environment)
    if status:
        raise OnlineBuildError(f'Could not configure the online runtime: {reason}')
    if build is not None and not compiler_ids_known(build):
        raise OnlineBuildError('CMake could not identify the online runtime compilers as Clang. See CMakeConfigureLog.yaml.')
    status, reason = _cmake_run(compile_runtime, environment)
    if status and reason.startswith(_DIRTY_MANIFEST):
        print('The online build files stayed out of date. Refreshing the online build and retrying once.', flush=True)
        # The Builder configures CMake explicitly every time. Suppress Ninja's
        # redundant regeneration so a stale or future input timestamp cannot loop.
        status, reason = _cmake_run(
            configure[:1] + ['--fresh', '-DCMAKE_SUPPRESS_REGENERATION=ON'] + configure[1:], environment)
        if status:
            raise OnlineBuildError(f'Could not refresh the online build files: {reason}')
        if build is not None and not compiler_ids_known(build):
            raise OnlineBuildError('CMake could not identify the online runtime compilers as Clang. See CMakeConfigureLog.yaml.')
        status, reason = _cmake_run(compile_runtime, environment)
    if status:
        raise OnlineBuildError(f'Could not build the online runtime: {reason}')


def cmake_literal(value):
    """A CMake bracket argument preserves Unicode and avoids variable/escape expansion."""
    value = str(value)
    equals = ''
    while ']' + equals + ']' in value:
        equals += '='
    return '[' + equals + '[' + value + ']' + equals + ']'


def prepare_cmake_glob_fix(cmake, archive):
    """Fix CMake 4.1's compiler module glob when its installation path contains brackets."""
    cmake_root = Path(cmake).parent.parent
    module = cmake_root / 'share/cmake-4.1/Modules/CMakeCompilerIdDetection.cmake'
    member = Path(TOOLS[0][4]).parts[0] + '/share/cmake-4.1/Modules/CMakeCompilerIdDetection.cmake'
    with zipfile.ZipFile(archive) as z:
        original = z.read(member).decode('utf-8')
    # CMake's glob supports character classes; turn each literal bracket into one.
    root = ''.join('[[]' if c == '[' else '[]]' if c == ']' else c for c in cmake_root.as_posix())
    replacements = {
        '"${CMAKE_ROOT}/Modules/Compiler/*-DetermineCompiler.cmake"':
            cmake_literal(root + '/share/cmake-4.1/Modules/Compiler/*-DetermineCompiler.cmake'),
        '"${CMAKE_ROOT}/Modules/Compiler/*-${nonlang}-DetermineCompiler.cmake"':
            '"' + root.replace('\\', '/').replace('"', '\\"').replace('$', '\\$') +
            '/share/cmake-4.1/Modules/Compiler/*-${nonlang}-DetermineCompiler.cmake"',
    }
    text = original
    for before, after in replacements.items():
        if text.count(before) != 1:
            raise OnlineBuildError('The pinned CMake compiler detection module has changed.')
        text = text.replace(before, after)
    if module.read_text(encoding='utf-8') != text:
        with tempfile.NamedTemporaryFile('w', encoding='utf-8', newline='\n', dir=module.parent, delete=False) as f:
            temporary = f.name
            f.write(text)
        try:
            os.replace(temporary, module)
        finally:
            if os.path.exists(temporary):
                os.unlink(temporary)


_CMAKE_PATH = re.compile(r'[A-Za-z0-9_ .:/\\~-]+')
# Ninja may resolve the actual work folder before changing directories. Leave
# room below its Windows path limit for CMake's generated object/temp names.
_MAX_DIRECT_WORK = 150
_ONLINE_ARCHIVES = ('libwonder_online.a', 'datachannel/libdatachannel-static.a',
                    'datachannel/deps/usrsctp/usrsctplib/libusrsctp.a', 'mbedtls/library/libmbedtls.a',
                    'mbedtls/library/libmbedx509.a', 'mbedtls/library/libmbedcrypto.a',
                    'mbedtls/3rdparty/everest/libeverest.a', 'mbedtls/3rdparty/p256-m/libp256m.a',
                    'datachannel/deps/libjuice/libjuice-static.a')


def needs_build_alias(*paths):
    # Ninja's Windows archive rules run via cmd.exe, and CMake also parses
    # semicolons and brackets. Keep the entire native build away from both.
    return any(not _CMAKE_PATH.fullmatch(os.fspath(path)) or len(os.fspath(path)) > _MAX_DIRECT_WORK for path in paths)


@contextmanager
def plain_windows_directory(directory):
    if not needs_build_alias(directory):
        yield directory
        return

    # A user's TEMP path may contain the same characters as the install.
    # SUBST runs directly (no shell) and is needed only in that case.
    subst = Path(os.environ.get('SystemRoot', r'C:\Windows')) / 'System32/subst.exe'
    for letter in reversed('DEFGHIJKLMNOPQRSTUVWXYZ'):
        drive = letter + ':'
        if os.path.lexists(drive + '\\'):
            continue
        try:
            result = subprocess.run([str(subst), drive, str(directory)], capture_output=True)
        except OSError as error:
            raise OnlineBuildError(f'Could not create a plain path for the online build: {error}') from error
        if result.returncode:
            continue
        try:
            yield Path(drive + '\\')
        finally:
            subprocess.run([str(subst), drive, '/D'], capture_output=True)
        return
    raise OnlineBuildError('Could not find a free drive letter for the temporary online build path.')


@contextmanager
def online_build_paths(out, source, compiler):
    if os.name != 'nt' or not needs_build_alias(out, source, compiler):
        yield out, source, compiler
        return

    import _winapi

    # Resolve physical paths before entering this function. Do not resolve the
    # junctions below: the whole point is to keep the native tools on plain paths.
    with tempfile.TemporaryDirectory(prefix='wondershot-online-') as directory:
        with plain_windows_directory(Path(directory)) as root:
            aliases = []
            work = root / 'work'
            local_work = len(os.fspath(out)) > _MAX_DIRECT_WORK
            try:
                for name, target in (('work', out), ('source', source), ('compiler', compiler.parent.parent)):
                    link = root / name
                    if name == 'work' and local_work:
                        link.mkdir()
                        continue
                    try:
                        _winapi.CreateJunction(str(target), str(link))
                    except OSError as error:
                        raise OnlineBuildError(f'Could not prepare the online build {name} path: {error}') from error
                    aliases.append(link)
                yield work, root / 'source', root / 'compiler' / compiler.relative_to(compiler.parent.parent)
            finally:
                # Only remove junctions created by this call, never their targets.
                for link in reversed(aliases):
                    os.rmdir(link)


def libraries(out, compiler, jobs):
    """Called by the ordinary Builder. No game data, Git, Perl or pip is required."""
    out = Path(out).resolve()
    source = ROOT / 'host' / 'wonder_online'
    compiler = Path(compiler).resolve()
    out.mkdir(parents=True, exist_ok=True)
    with online_build_paths(out, source, compiler) as (work, build_source, build_compiler):
        if not work.samefile(out):
            # A junction cannot help a tool that resolves it before chdir.
            # Compile physically in the short temporary folder in this case.
            for name, sha, *_ in TOOLS:
                cached = out / 'online-tools' / (name + '-' + sha[:12] + '.zip')
                if cached.is_file():
                    staged = work / 'online-tools' / cached.name
                    staged.parent.mkdir(exist_ok=True)
                    shutil.copyfile(cached, staged)
        _compile_libraries(work, build_source, build_compiler, jobs)
        compiled = [work / 'online' / name for name in _ONLINE_ARCHIVES]
        if not all(path.is_file() for path in compiled):
            raise OnlineBuildError('The online runtime build did not produce all libraries')
        paths = [str(out / 'online' / name) for name in _ONLINE_ARCHIVES]
        if not work.samefile(out):
            for library, destination in zip(compiled, map(Path, paths)):
                destination.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(library, destination)
    return paths + ['-lws2_32', '-lwinhttp', '-lbcrypt', '-liphlpapi', '-lpthread']


def _compile_libraries(out, source, compiler, jobs):
    vendor = ROOT / 'third_party' / 'wonder-online'
    manifest = json.loads((vendor / 'sources.json').read_text(encoding='utf-8'))
    archive = vendor / 'sources.zip'
    if archive.stat().st_size != manifest['size'] or digest(archive) != manifest['sha256']:
        raise ValueError('Bundled online source checksum mismatch')
    dependencies = out / ('online-deps-' + manifest['sha256'][:12])
    if not (dependencies / '.complete').is_file():
        unpack(archive, dependencies)
        (dependencies / '.complete').write_text(manifest['sha256'], encoding='ascii')
    cmake, ninja = [tool(out / 'online-tools', spec) for spec in TOOLS]
    cmake_archive = out / 'online-tools' / ('cmake-' + TOOLS[0][1][:12] + '.zip')
    prepare_cmake_glob_fix(cmake, cmake_archive)
    build = out / 'online'
    build.mkdir(parents=True, exist_ok=True)
    toolchain = build / 'toolchain.cmake'
    toolchain.write_text('\n'.join([
        'set(CMAKE_SYSTEM_NAME Windows)',
        'set(CMAKE_C_COMPILER ' + cmake_literal(compiler.as_posix()) + ')',
        'set(CMAKE_CXX_COMPILER ' + cmake_literal(compiler.with_name('clang++.exe').as_posix()) + ')',
        'set(CMAKE_C_COMPILER_TARGET x86_64-w64-mingw32)',
        'set(CMAKE_CXX_COMPILER_TARGET x86_64-w64-mingw32)',
    ]) + '\n', encoding='utf-8', newline='\n')
    environment = dict(os.environ)
    environment['PATH'] = str(compiler.parent) + os.pathsep + environment.get('PATH', '')
    print('Building the native online runtime (incremental)', flush=True)
    configure = [str(cmake), '-S', str(source), '-B', str(build), '-G', 'Ninja',
                 '-DCMAKE_TOOLCHAIN_FILE=' + str(toolchain), '-DCMAKE_MAKE_PROGRAM=' + str(ninja),
                 '-DCMAKE_BUILD_TYPE=Release', '-DWONDER_DEPS=' + dependencies.as_posix()]
    compile_runtime = [str(cmake), '--build', str(build), '--target', 'wonder_online', '-j', str(max(1, min(jobs, 4)))]
    _build_runtime(configure, compile_runtime, cmake_source_args(build, source, check_compiler=True), environment, build)


def redirect_socket(objects, compiler, out):
    """Redirect only Wonder's one private discovery initializer call, in a local copy."""
    matches = [path for path in objects if Path(path).name == 'code_019.o']
    if len(matches) != 1:
        raise ValueError('Wonder discovery initializer object is missing or ambiguous')
    source = Path(matches[0])
    symbols = subprocess.check_output([str(Path(compiler).with_name('llvm-nm.exe')), '--undefined-only', str(source)], text=True)
    if sum(line.strip().endswith(' f_83e23480') for line in symbols.splitlines()) != 1:
        raise ValueError('The supported Wonder discovery initializer reference changed')
    # Do not rename the SDK definition or other callers. This object's relocation is the one call.
    target = Path(out) / 'wonder_discovery.o'
    subprocess.run([str(Path(compiler).with_name('llvm-objcopy.exe')),
                    '--redefine-sym=f_83e23480=hos_wonder_discovery_socket_init', str(source), str(target)], check=True)
    return [str(target) if Path(path) == source else path for path in objects]
