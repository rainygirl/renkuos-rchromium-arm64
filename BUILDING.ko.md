# R Chromium 빌드하기 (arm64, x86_64)

[English](BUILDING.md) | **한국어**

이 저장소는 하나의 Chromium 트리에서 64비트 Haiku용(AArch64와 x86_64)
Chromium **154.0.8036.0**을 빌드합니다. Chromium 체크아웃은 수십 GB라서 이
저장소에 포함하지 않습니다. 받아 둔 `chromium/src` 위에 `port/`를 적용하는
방식입니다.

크로스 컴파일로 진행하는 긴 빌드이고, 일부 단계는 수작업으로 진행되었습니다.
이 저장소의 스크립트로 확인하지 못한 내용에는 **(미검증)** 이라고 표시했습니다.

## 개요

포트는 네 부분으로 이루어지며, 각각 따로 빌드합니다.

| 계층 | 위치 | 내용 |
| --- | --- | --- |
| 크로스 툴체인 | `toolchain-build/` | Haiku arm64 sysroot, Python 3.14, gn/ninja, clang/lld 19.1.7 (arm64 전용입니다. 미리 빌드된 Haiku arm64 툴체인이 없기 때문입니다) |
| Rust | `rust/` | `aarch64-unknown-haiku` 타깃을 추가한 rustc입니다. Chromium의 Rust는 끌 수 없습니다(`//skia:bridge_rust_side`) |
| 포트 | `port/` | `apply-haiku-port.sh`와 `port-*.py`가 Chromium 트리를 수정합니다. `port/files/`에는 포트가 새로 추가하는 파일이 통째로 들어 있습니다 |
| BeAPI 심 | `haiku_shim/` | `libchromium_haiku.so`, 즉 `BWindow`/`BView` 코드입니다. Chromium의 clang이 아니라 Haiku의 gcc로 빌드합니다 |

arm64 이미지에는 `A0001` runtime_loader TLSDESC 패치(`haiku_kernel_patches/`)도
필요합니다. 이 패치가 없으면 `thread_local`을 쓰는 바이너리가 로드되지 않습니다.
순정 x86_64 Haiku에는 커널 패치가 필요 없습니다.

## 준비물

- **Linux 빌드 호스트.** 기록된 빌드는 Apple Silicon 위의 arm64 Linux
  컨테이너(Ubuntu 24.04)에서 진행했습니다. x86_64는 x86_64 Linux
  호스트(`build-x64.sh`)에서도 빌드할 수 있습니다.
- **depot_tools**는 컨테이너 자체 파일시스템에 두어야 합니다. depot_tools는
  캐시에 `flock()`을 거는데, virtiofs 바인드 마운트에서는 이 호출이 `EAGAIN`으로
  실패합니다.
- **디스크:** Chromium을 받는 데 약 27 GB가 들고, 출력 디렉터리가 추가로
  필요합니다. rustc 빌드에도 약 6 GB가 더 듭니다.
- **시간:** arm64 전체 빌드는 ninja 엣지 약 71,000개로, Apple Silicon Mac에서
  `-j 14`로 약 10시간이 걸립니다. x86_64 `content_shell` 클린 빌드는 약 13,500
  단계이고 몇 시간이 걸립니다. clang/lld 빌드는 두어 시간, rustc는 약 15분입니다.
  메모리 사용량은 측정하지 않았습니다(미검증).
- **arm64:** 크로스 툴(`aarch64-unknown-haiku-*`, gcc)로 구성한 Haiku arm64
  빌드 트리가 필요합니다. `toolchain-build/make-sysroot.sh`가 그 트리의
  `haiku_devel` 패키지와 빌드 결과물로 sysroot를 구성합니다.
- **x86_64:** Haiku의 x86_64 크로스 gcc(13.3.0, Haiku buildtools로 빌드한 것)와,
  `haiku_devel`이 설치된 x86_64 Haiku 시스템에서 복사한 sysroot가 필요합니다.

  ```sh
  # Haiku 머신에서
  cd / && tar cf - boot/system/develop/headers boot/system/develop/lib \
      boot/system/lib boot/system/develop/tools/lib/gcc > haiku-sysroot-x64.tar
  ```

스크립트의 기본값은 원 작성자의 컨테이너 구성을 가리킵니다. 스크립트가 읽는
환경 변수(`SRC`, `SYSROOT`, `RUSTBUILD_DIR`, `RENKU_GEN`, `RENKU_TREE`,
`PYBUILD_DIR` 등)를 설정하거나, 아래처럼 인자를 넘기십시오.
`rust/build-rust-arm64.sh`는 arm64 크로스 툴 위치를 `CT=` 줄에 고정해 두었으므로,
그 줄을 자신의 구성에 맞게 고쳐야 합니다.

## 1. Chromium 154.0.8036.0 받기

```sh
git clone https://chromium.googlesource.com/chromium/tools/depot_tools
export PATH=$PWD/depot_tools:$PATH
mkdir chromium && cd chromium
fetch --nohooks chromium
cd src
git checkout 154.0.8036.0
gclient sync -D --with_branch_heads --with_tags
```

`port/README.md`에는 `fetch --nohooks --no-history chromium`이 기록되어 있습니다.
위의 체크아웃과 동기화 단계는 릴리스 태그를 받을 때 쓰는 depot_tools의 표준
절차이며, 이 저장소에는 적혀 있지 않습니다(미검증).

## 2. 툴체인과 Rust (arm64)

```sh
toolchain-build/build-all-arm64.sh          # sysroot, Python, gn/ninja, clang/lld; 끝난 단계는 건너뜀
rust/build-rust-arm64.sh                    # curl 필요; rustc를 받아 타깃을 추가
rust/install-rust-toolchain.sh <chromium-src>   # third_party/rust-toolchain에 교체 설치
```

`install-rust-toolchain.sh`는 번들된 툴체인을 `third_party/rust-toolchain.orig`로
보관하고, 컴파일러와 그 라이브러리만 교체합니다. Chromium은 crubit의
`cc_bindings_from_rs`를 x86_64 바이너리로만 제공합니다.
`rust/build-crubit-arm64.sh`는 같은 rustc로 arm64 Linux 호스트용 바이너리를
빌드합니다. 새로 빌드할 때 이 단계가 필요한지는 기록되어 있지 않습니다(미검증).

x86_64는 순정 rustc로 빌드하므로 이 단계가 필요 없습니다.

## 3. 포트 적용

```sh
port/apply-haiku-port.sh <chromium-src>
python3 port/port-ozone.py <chromium-src>     # Ozone 플랫폼, ui/ozone/platform/haiku
python3 port/port-x64.py <chromium-src>       # x86_64 전용; x64 분기만 추가하고 arm64는 건드리지 않음
```

`apply-haiku-port.sh`는 다시 실행해도 안전합니다. 실행 순서는 다음과 같습니다.
먼저 `port-build-config.py`, `port-buildconfig-gn.py`, `port-rust-gni.py`를
실행하고, 이어서 소스 수정 스크립트(`port-feature-flags.py`부터 스크립트에 나열된 나머지 `port-*.py`까지)를
실행합니다. 그다음 `port/files/`를 트리에 복사하고, `haiku-port.diff`를
`--forward`로 적용한 뒤 `port-gfx-sources.py`를 실행합니다. 마지막으로
`port-shell-extensions.py`를 실행합니다. 순서 규칙은 하나뿐입니다.
`port-rust-gni.py`가 `port-crubit.py`보다 먼저 실행되어야 합니다.
`haiku-port.diff`의 일부 hunk가 이미 적용되었다고 나오는 것은 정상입니다.
2026-10-25에 154.0.8036.0 클린 체크아웃(x64)에서 이 단계를 거친 뒤 `gn gen`이
성공했습니다.

## 4. BeAPI 심 빌드

BeAPI 서브클래스는 Chromium의 `-fno-rtti` clang 오브젝트 안에 둘 수 없습니다.
libbe가 모든 윈도 메시지에 `dynamic_cast`를 실행하는데, `type_info`가 없으면
크래시가 나기 때문입니다. 그래서 이 클래스들은 **libbe를 빌드한 gcc**로
`libchromium_haiku.so`에 따로 컴파일하고, Ozone `source_set`이
`libs = [ "be", "chromium_haiku" ]`로 링크합니다(`haiku_shim/haiku_shim.h` 참고).
`content_shell`을 링크하기 전에 심을 먼저 빌드하십시오.

**arm64** (스크립트가 없으며, 아래는 기록된 명령입니다):

```sh
CXX=<cross-tools>/bin/aarch64-unknown-haiku-g++
$CXX --sysroot=<sysroot> -O2 -fPIC -c haiku_shim/haiku_shim.cc -o haiku_shim.o
$CXX --sysroot=<sysroot> -shared haiku_shim.o \
    -Wl,-soname,libchromium_haiku.so -Wl,--hash-style=both \
    -Wl,-z,max-page-size=0x1000 \
    -L<sysroot>/boot/system/lib -lbe -lstdc++ -lroot -o libchromium_haiku.so
cp libchromium_haiku.so <sysroot>/boot/system/lib/
cp libchromium_haiku.so <sysroot>/boot/system/develop/lib/
```

- `-fPIC`, `-shared`: ET_DYN 실행 파일에 로드되는 공유 라이브러리이기
  때문입니다.
- `-Wl,-soname,libchromium_haiku.so`: `content_shell`의 `DT_NEEDED`는 빌드
  경로가 아니라 Haiku 로더가 앱의 `lib/`에서 찾을 수 있는 이름만 담아야 합니다.
- `-Wl,-z,max-page-size=0x1000`: gcc는 기본적으로 arm64 세그먼트를 64 KB로
  정렬하는데, Haiku arm64 runtime_loader는 이런 세그먼트를 잘못 매핑하거나
  거부합니다("Could not map image: Bad data"). `llvm-readelf -lW`로
  확인하십시오. text 세그먼트를 뺀 모든 LOAD 세그먼트의 Align이 `0x1000`이어야
  합니다. 같은 이유로 포트의 gn 설정은 Chromium 자체도 `-z max-page-size=4096`으로
  링크합니다.

기록에는 결과물을 sysroot의 `lib/`와 `develop/lib/`에 복사한다고 되어 있습니다.
위의 `-L` 경로는 `make-sysroot.sh`가 만드는 구성을 가정한 것입니다(미검증).

**x86_64:**

```sh
sh haiku_shim/build-shim.sh <sysroot> <cross-tools>/bin/x86_64-unknown-haiku-g++
# 크로스 gcc가 없으면, ssh로 접속할 수 있는 Haiku x86_64 머신에서:
sh haiku_shim/build-shim-vm.sh <ssh-host> <sysroot>
```

두 스크립트 모두 라이브러리를 `<sysroot>/boot/system/lib`에 넣고 `develop/lib`에
링크를 만듭니다.

심의 `Delegate` 인터페이스는 두 컴파일러가 함께 쓰는 vtable입니다. 새 콜백은
기존 슬롯이 밀리지 않도록 맨 뒤에 추가하고, 순수 가상 함수로 만들지 마십시오.
심과 Chromium은 함께 다시 빌드해야 합니다.

## 5. 구성과 빌드

arm64:

```sh
cd <chromium-src>
gn gen out/haiku-arm64 --args='
    target_os="haiku" target_cpu="arm64"
    is_debug=false symbol_level=0
    haiku_sysroot="<sysroot>"
    haiku_gcc_lib_dir="<aarch64-unknown-haiku-gcc -print-file-name=crtbeginS.o 의 디렉터리>"
    use_partition_alloc_as_malloc=false
    enable_backup_ref_ptr_support=false
    use_allocator_shim=false'
ninja -C out/haiku-arm64 -k 0 content_shell
```

x86_64: x86_64 Linux 호스트에서는 `build-x64.sh`가 포트 적용, `gn gen`, `ninja`,
dist 단계를 모두 처리합니다.

```sh
SRC=<chromium-src> SYSROOT=<sysroot> ./build-x64.sh     # SKIP_PORT=1, JOBS, KEEP
```

arm64 Linux 호스트에서는 `build-x64-on-arm64-host.sh`가 같은 일을 합니다.
V8에는 x64 시뮬레이터가 없으므로 `mksnapshot`은 실제 x86-64 Linux 바이너리로
실행되어야 합니다. `setup-x64-host.sh`가 amd64 sysroot와 multiarch libc를
설치하고, 실행은 Rosetta의 binfmt 핸들러(Docker Desktop)가 맡습니다.
qemu-user 8.2에서는 이 바이너리가 크래시합니다. 두 x86_64 스크립트 모두
`use_v8_context_snapshot = false`를 설정하므로, 호스트용으로 Blink를 한 번 더
빌드할 필요가 없습니다.

**할당자 플래그 세 개는 반드시 넣어야 하며, 함께 움직입니다.** PartitionAlloc을
malloc으로 쓰면 x.com에서 V8의 AstValueFactory가 열 번 중 일곱 번꼴로 렌더러를
죽입니다. `allocator.gni`는 BackupRefPtr에 PartitionAlloc을 요구합니다.
PartitionAlloc 없이 할당자 심을 쓰면 glibc 디스패치로 넘어가는데, 이것은
`__libc_malloc`을 호출하므로 Haiku에서 링크되지 않습니다. 조사 기록은
`docs/history/2026-09-v8-astvaluefactory-partitionalloc.md`에 있습니다.

`ninja -k 0`으로 빌드하면 첫 오류에서 멈추지 않고 한 번에 모든 오류를 모을 수
있습니다.

## 6. 패키징

배포할 `RChromium/` 디렉터리를 구성합니다. 들어갈 파일은 `content_shell`(strip한
것), `content_shell.pak`, `icudtl.dat`, `snapshot_blob.bin`(arm64는
`v8_context_snapshot.bin`도 필요), `locales/`, `lib/libchromium_haiku.so`,
`lib/libtest_trace_processor.so`, `fonts/`입니다. `fonts/`는
`packaging/fetch-fonts.sh <dir>/fonts`로 채웁니다. 이 스크립트는 버전을 고정하고
체크섬을 확인한 Noto CJK, 아랍어, 컬러 이모지 폰트를 내려받습니다. x86_64
스크립트의 dist 단계는 이 작업을 자동으로 합니다. 그다음:

```sh
packaging/make-release-tarball.sh <dir> [out]            # arm64 -> rchromium-arm64.tar.gz + .sha256
packaging/x86_64/make-release-tarball.sh <dir> [out]     # x86_64
```

**hpkg.** Haiku x86_64에서는 `packaging/x86_64/make-hpkg.sh <dist> [out]`로
로컬 테스트용 단독 패키지를 만들 수 있습니다. 아이콘과 앱 시그니처가 BFS
속성이라서 Haiku에서 실행해야 합니다. arm64 hpkg를 처음부터 만드는 스크립트는
없습니다. 기록된 방법은 Haiku 머신 없이 할 수 있습니다. Haiku 빌드 트리에 있는
Linux용 `package` 도구로 이전 리비전을 다시 묶습니다.

```sh
package extract rchromium-<old>.hpkg              # 빈 디렉터리에서
# apps/RChromium/content_shell 과 lib/libchromium_haiku.so 교체
# .PackageInfo 의 리비전 올리기
package create -z zlib -2 -C . -i .PackageInfo rchromium-<new>.hpkg
```

(`package create`의 플래그 가운데 `-z zlib -2`를 뺀 나머지는 x86 저장소에
기록된 명령을 따른 것이며, arm64에서는 미검증입니다.) 이 과정에서 BFS 속성은
그대로 유지되었습니다.

- **zstd가 아니라 zlib으로 압축하십시오.** zstd로 압축한 hpkg는 arm64 커널에서
  아무 오류 없이 빈 채로 설치됩니다. 파일의 18-19번째 바이트를 확인하십시오.
  `0001`이면 zlib, `0002`이면 zstd입니다.
- **`vendor`는 정확히 `Haiku Project`여야 합니다.** 그렇지 않으면
  `package_repo`가 저장소 인덱스 생성을 거부합니다.
  (`packaging/x86_64/rchromium.PackageInfo`는 이 규칙을 따르지만, 예전 파일인
  `packaging/Chromium.PackageInfo`는 따르지 않습니다.)
- 큰 링크가 끝날 때마다 `readelf -d`로 확인하십시오. 크로스 빌드한 바이너리의
  `DT_NEEDED`에 sysroot 절대 경로가 들어갈 수 있으며, `patchelf`로 파일 이름만
  남길 수 있습니다.

릴리스 배포는 메인테이너가 합니다.

이미 배포한 패키지로 GitHub 릴리스를 만들면, 릴리스와 패키지 저장소에 정확히
같은 빌드가 들어갑니다:

```sh
packaging/release-from-hpkg.sh --repo-url <패키지 저장소 URL> --title "..." \
    --notes notes.md v<버전>-<리비전> rchromium-<ver>-<rev>-arm64.hpkg \
    rchromium-<ver>-<rev>-x86_64.hpkg
```

각 hpkg가 저장소의 파일과 같은지 확인하고, 풀어서 `install.py`용 tarball을
만든 뒤 릴리스를 만듭니다(이미 있으면 첨부 파일만 바꿉니다). Haiku의
`package` 도구가 필요합니다(`PACKAGE_TOOL`, `PATH`, 또는 빌드 컨테이너 안의
도구를 `PACKAGE_DOCKER` / `PACKAGE_DOCKER_TOOL`로 지정). `--dry-run`은 올리기
직전에 멈춥니다.


## 7. 테스트

`smoke/run.sh`는 Haiku/RenkuOS 디스크 이미지 위에 일회용 qcow2 오버레이를 만들어
QEMU로 부팅합니다. 사용자와 같은 방식으로 패키지를 설치하고, DevTools 프로토콜로
example.com, google.com, news.naver.com을 엽니다. 페이지가 로드되지 않거나
살아남은 렌더러가 없으면 실패로 처리합니다.

```sh
smoke/run.sh <base-image> --arch arm64 --hpkg rchromium-<version>-arm64.hpkg
```

호스트에는 `qemu-system-aarch64`, `qemu-img`, `python3`, `ssh`가 필요합니다.
비밀번호 로그인이 되지 않으므로, 게스트 이미지는 부팅할 때 sshd를 띄우고 사용자의
키를 신뢰해야 합니다(`--key`/`SMOKE_SSH_KEY`, `--user`). 결과는
`smoke/out/<timestamp>/`에 남습니다. 자세한 내용은 `smoke/README.md`를 참고하십시오.
arm64는 처음부터 끝까지 실행해 보았습니다. `--arch x86_64`는 스크립트에 들어
있지만 한 번도 실행하지 않았습니다.

실제 머신에서 ssh로 `screenshot`을 찍으면 검은 화면만 나옵니다. 대신
`--remote-debugging-port`, ssh 터널, `Page.captureScreenshot`을 쓰십시오.
게스트 시계가 1970년으로 돌아가 있으면 테스트 전에 먼저 맞추십시오. 그렇지
않으면 TLS가 `ERR_CERT_DATE_INVALID`로 실패합니다.

## 메모리 압박과 페이지 내려놓기(discard)

Chrome은 메모리가 부족해지면 한동안 보지 않은 탭을 내려놓습니다. Haiku의
Chromium에는 그 부품이 하나도 없었습니다. `CreateMemoryPressureMonitor()`는
Haiku에서 감시기를 만들지 않았고,
`SystemMemoryPressureEvaluator::CreateDefaultSystemEvaluator()`에는 Haiku
경우가 없었으며, content_shell에는 탭 관리자가 없고
(`chrome/browser/resource_coordinator`와 `performance_manager`가 빌드되지
않아 `chrome://discards`나 discard를 조정하는 Chrome 기능은 작동할 대상이
없습니다), `WebContents::Discard()`는 Android 외에서 꺼진
`features::kWebContentsDiscard` 뒤에 있습니다. 154 포트(arm64 -35, x86_64
-26부터)는 이제 모두 갖췄고, Chromium 114(x86)는 여전히 없습니다(아래).

**154: 포트가 더하는 것** (`port/port-memory-pressure.py`,
`port/files/components/memory_pressure/`, 셸 delegate):

1. **Haiku 평가기**,
   `components/memory_pressure/system_memory_pressure_evaluator_haiku.{h,cc}`.
   5초마다 `get_system_info()`를 읽습니다. 여유 메모리는 `(max_pages -
   used_pages) * B_PAGE_SIZE`로, `sysinfo -mem`이 보여 주고 런처 경고가 읽는
   값입니다(`used_pages`에는 파일 캐시가 이미 빠져 있습니다). RAM의 한 비율
   아래에서 MODERATE, 다른 비율 아래에서 CRITICAL을 투표하며 투표 방식은
   Windows 평가기와 같습니다. 새 수준은 바로 알리고, 이어지는 MODERATE는
   10초마다, CRITICAL은 5초마다 다시 알립니다. 비율은
   `--rch-memory-pressure=<moderate>,<critical>`(퍼센트, 기본 `25,12`, `off`는
   평가기를 끔)에서 옵니다. 시작할 때와 수준이 바뀔 때마다 MB 단위 기준과 함께
   `[RCH] memory pressure: ...`를 기록합니다. `port-memory-pressure.py`가
   이것을 `components/memory_pressure/BUILD.gn`의 `is_haiku`에 넣고,
   `CreateDefaultSystemEvaluator()`에서 돌려주고,
   `CreateMemoryPressureMonitor()`의 `#if`에 `BUILDFLAG(IS_HAIKU)`를 더합니다.
2. **수준이 렌더러에 닿습니다.** `RenderProcessHostImpl::OnMemoryPressure()`는
   Android와 CastOS에서만 자식 프로세스로 전달하는데, 스크립트가 Haiku를
   더합니다. 렌더러는 Blink 메모리 캐시와 글꼴을 비우고, V8 가비지를 모으고,
   디코딩한 이미지를 버립니다. 페이지 메모리 대부분이 여기에 있습니다. 브라우저
   프로세스의 리스너(cc, Skia, 네트워크 서비스, 뒤로 가기 캐시)도 듣습니다.
3. **셸의 discard** (`shell_platform_delegate_haiku.cc`의 `ShellDiscarder`).
   여기서는 창 하나가 페이지 하나이므로, CRITICAL에서 가장 오래 뒤에 있던
   창을 내려놓습니다. `WebContents::Discard()`(스크립트가 Haiku에서
   `kWebContentsDiscard`를 켭니다)는 페이지와 그 몫의 렌더러를 비우지만 창과
   방문 기록은 남깁니다. 활성 창, 소리를 내거나 캡처 중이거나 아직 불러오는
   창, http(s) 페이지가 아닌 창은 건드리지 않고, `--rch-discard=<분>`(기본 5,
   `off`는 끔)보다 오래 비활성인 창만, 30초에 한 창까지만 내려놓습니다(한 번
   비운 메모리가 반영된 뒤 다음을 판단). 이 플랫폼에서 Aura는 활성화를 추적하지
   않으므로(`WindowTreeHostPlatform::OnActivationChanged`가 비어 있음)
   `HaikuWindow`가 BWindow의 활성화를
   `HaikuToolbarObserver::OnWindowActivationChanged()`로 delegate에 넘기고,
   discarder는 그것으로 마지막 활성 시각을 따로 기록합니다.
   `GetLastActiveTimeTicks()`로는 안 됩니다. 다른 창 뒤에 있는 Haiku 창은
   Aura에 계속 VISIBLE이라 `WasShown()`이 그것을 갱신하지 않고, 같은 이유로
   탐색 컨트롤러가 내려놓은 페이지를 스스로 다시 불러오지 않습니다. 그래서 창이
   다시 활성화되면 discarder가 `GetController().LoadIfNecessary()`를 부릅니다.
4. **사용자에게 알립니다.** 내려놓은 창의 제목에는 다시 불러올 때까지
   " (unloaded to free memory)"가 붙고, `notify` 알림("A page was unloaded to
   free memory", 메시지 ID `rchromium-discard`라서 새 알림이 이전 것을 대신함)이
   페이지 이름을 알려 줍니다. 로그에는 `[RCH] memory is critical; discarded
   <url> (inactive N s)`가 남습니다.

런처는 `launcher.conf`의 `memory_pressure=25,12`, `discard_after_min=5`(README
"메모리가 부족할 때")로 `--rch-memory-pressure`와 `--rch-discard`를 넘깁니다.
설치한 웹 앱의 런처는 둘 다 넘기지 않아 기본값을 씁니다. Chrome과 같이 방문
기록은 남고 입력 내용과 스크롤 위치는 사라집니다.

5. **커널 버그.** 처음 CRITICAL이 되자 arm64 VM 전체가 커널 디버거로
   들어갔습니다. 브라우저 메인 스레드의 `_user_unmap_memory` 아래
   `wait_if_address_range_is_wired()`에서 `PANIC: _mutex_lock(): double
   lock`. CRITICAL에서 브라우저는 discardable 공유 메모리 조각을
   비우고(`madvise(MADV_FREE)`) 해제(`munmap`)하는데, Haiku의
   `discard_area_range()`(`src/system/kernel/vm/vm.cpp`)는 사설 익명 메모리가
   아닌 캐시에서 `vm_area_get_locked_cache()`로 잠근 캐시를 풀지 않고 일찍
   돌아갑니다. 그 범위의 다음 `munmap()`이 다시 잠그다가 패닉합니다. 20줄짜리
   프로그램(`shm_open`, 공유 `mmap`, `madvise(MADV_FREE)`, `munmap`)도 똑같이
   패닉하고, `MADV_DONTNEED`는(Haiku가 무시하므로) 괜찮습니다.
   `port-memory-pressure.py`는 Haiku에서 `DiscardableSharedMemory::Purge()`의
   `madvise()`를 뺍니다. 커널은 이런 페이지를 어차피 버리지 않으며 메모리는
   해제할 때 돌아옵니다. 커널 수정은 그 이른 `return B_OK` 앞의
   `vm_area_put_locked_cache(cache)`이고, 그 전까지는 공유 매핑에 대한 다른
   `MADV_FREE`도 같은 패닉을 일으킵니다.

arm64에서 시험했습니다(`smoke/run.sh`, M4의 QEMU). 패키지가 설치되고 스모크
페이지 세 개가 열리며, 평가기가 기준(4090 MB 중 1022 MB, 490 MB)을
기록합니다. `--rch-memory-pressure=99,98 --rch-discard=0`(처음부터 CRITICAL)로
한 페이지에서 연 세 창(example.com, Wikipedia, Hacker News)에서는 뒤의 창이
30초 간격으로 하나씩 내려놓아지고 제목이 "... (unloaded to free memory)"가
되었으며, 그 창을 활성화하면(`hey <팀> set Active of Window <n> to true`)
페이지를 다시 불러오고 제목이 돌아왔고, 다음 discard는 다른 뒤 창을
골랐습니다. 알림은 페이지 제목과 브라우저 아이콘으로 뜹니다. 패닉은 없습니다
(5번 전에는 첫 CRITICAL에서 패닉). 내려놓을 창이 없는 CRITICAL이 이어지면 1분에
한 번만 기록합니다. x86_64는 컴파일과 링크만 확인했습니다(실행할 x86_64 Haiku
기계가 없었습니다). 이 포트 스크립트 뒤 증분 빌드는 14-250 단계, M4에서
아키텍처마다 약 1분입니다.

**114(x86): 하지 않았습니다.** 154 패치보다 많은 것이 필요합니다.

- 위와 같은 평가기(114는 Haiku용 `base::GetSystemMemoryInfo()`를 선언만 하고
  정의하지 않으므로 `get_system_info()`를 직접 쓰는 편이 간단합니다).
- 114에서는 렌더러 전달이 더 많은 곳에서 Android 전용입니다.
  `content/common/child_process.mojom`의 `ChildProcess.OnMemoryPressure`,
  `content/child/child_thread_impl.cc`의 처리기,
  `RenderProcessHostImpl::NotifyMemoryPressureToRenderer()`가 모두
  `BUILDFLAG(IS_ANDROID)` 아래에 있어서 mojom과 널리 포함되는 헤더를 바꿔야
  합니다. 없으면 브라우저 프로세스의 리스너만 듣습니다(저메모리 모드의
  in-process 네트워크 서비스 포함).
- 114에는 제자리 `Discard()`가 없고 `SetWasDiscarded()`만 있습니다. 같은
  `BrowserContext`로 새 `WebContents`를 만들어
  `CopyStateFrom(&old->GetController(), /*needs_reload=*/true)` 하고
  discarded로 표시한 뒤 `Shell`에 바꿔 끼워야 합니다. `Shell`은
  `web_contents_`를 소유하고 창, 툴바, 확장, 메모리 부족 감시를 거기에 묶으므로
  `Shell::ReplaceWebContents()`가 필요하고, x86 포트의
  `shell_platform_delegate_aura.cc`(`WebContents*`를 키로 하는
  `ToolbarWidgets()` 포함)도 따라가야 합니다. 그리고 활성화할 때
  `LoadIfNecessary()`. x86 ozone 창도 활성화를 알려야 합니다.

그래서 x86 런처는 여전히 경고만 합니다(그쪽의 `packaging/memory-watch.sh`).
VAIO P(x86, 저메모리 모드)에서 한 페이지가 `window.open`으로 연 세 창
(Wikipedia, Hacker News, BBC News)으로 쟀을 때 사용 메모리가 229 MB와 261 MB
늘었고, 감시 프로세스는 648 KB를 쓰며, 경고는 한 번만 떴고(시험용 기준
1700 MB) 감시는 브라우저와 함께 끝났습니다.

## 디스크 사용량

런처는 `--disk-cache-size=<바이트>`로 HTTP 캐시와 코드 캐시의 한도를 정합니다
(`launcher.conf`의 `disk_cache_mb`, README "디스크 사용량"). content_shell은 이
스위치를 읽은 적이 없어서(Chrome은 `chrome/`에서 읽음)
`port/port-shell-disk-cache.py`가 그것으로
`NetworkContextParams.http_cache_max_size`와 생성 코드 캐시의 크기를 정하게
합니다. 없으면 둘 다 `disk_cache::PreferredCacheSize()`가 정하는 여유 공간의
몫을 쓰며, HTTP 캐시는 320 MB까지 갑니다. Chromium에는 몇 년 전부터 따로 된
미디어 캐시가 없으므로 `--media-cache-size`는 넘기지 않습니다.
`packaging/clean-profile.sh`는 요청할 때(`rchromium --clean-profile`)와,
런처에서 캐시가 한도의 두 배를 넘었을 때 캐시를 비웁니다. R Chromium
프로세스가 하나라도 돌고 있으면 거부합니다. Haiku의 `ps`는 명령줄을 64자에서
잘라서 브라우저가 어느 프로필을 열었는지 알 수 없기 때문입니다.

## 함정

- **출력 디렉터리를 마지막으로 빌드한 것과 같은 `ninja`를 쓰십시오.** 버전이 다른
  ninja가 "build log version is too old; starting over"를 출력하고 약 71,000개
  엣지를 모두 다시 빌드한 적이 있습니다. `third_party/ninja/ninja -n`으로 실행될
  엣지 수를 미리 볼 수 있습니다.
- **어디서나 4 KB 페이지를 쓰십시오**(위의 심 절 참고).
- **Chromium 트리 하나에 아키텍처가 둘입니다.** `apply-haiku-port.sh`를 다시
  실행하면 `port/files/`를 다시 복사하므로, 그 파일을 쓰는 arm64 오브젝트가 모두
  다시 빌드됩니다. x86_64 빌드에서는 `SKIP_PORT=1`로 이를 피할 수 있습니다. 트리를
  마지막으로 포팅한 뒤에 포트가 바뀌었다면 한 번은 전체를 다시 적용해야 합니다.
- **`port/` 아래를 바꾸면 두 아키텍처에 모두 영향이 갑니다.** 둘 다 빌드하고
  확인하십시오.
- **간헐적인 크래시는 여러 번 실행해서 확인해야 합니다.** 비교할 각 변형을 약 열
  번씩, 한 번의 부팅 안에서 번갈아 실행해 측정하십시오(`serve/`에 하네스가
  있습니다).
- **Haiku 실행 파일은 ET_DYN입니다.** 크래시를 심볼화하려면 출력된 이미지 맵에서
  이미지 베이스를 빼고 `aarch64-unknown-haiku-addr2line -Cfpie content_shell
  <offset>`을 실행하십시오. 시그널이라면 출력된 `elr`을 쓰십시오.
- `bash -c` 안에서 `pkill -f "ninja -C out/haiku-x64"`를 실행하면 자기 셸까지
  죽습니다. `pkill ninja`를 쓰십시오.

더 읽을거리: `port/README.md`(`//base`에 필요했던 작업; 9월 초에서 멈춰
있습니다), `rust/README.md`, `docs/X86_64.md`, `docs/SANDBOX.md`,
`docs/EXTENSIONS.md`, `docs/PARITY.md`, `docs/history/`.
