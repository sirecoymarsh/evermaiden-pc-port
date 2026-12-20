# 에버메이든 PC 포팅 도구

소장한 에버메이든 Switch 일본판 v0에서 한국어 Windows x64판을 만듭니다. 오프라인 도구에 Python, 컴파일러, 한국어 패치가 함께 들어 있습니다. 게임을 실행할 PC에는 x86-64-v3 지원 CPU와 Vulkan 그래픽 드라이버가 필요합니다.

[GitHub 릴리스 페이지 (최신 배포 파일 및 SHA-256)](https://github.com/sirecoymarsh/evermaiden-pc-port/releases) · [상세 사용법](port-kit/사용법.md) · [Switch용 한국어 패치](https://github.com/sirecoymarsh/evermaiden-switch-korean-patch/releases)

> 최신 Windows용 오프라인 포팅 도구(`EverMaiden-PC-Port-Windows-x64.zip`), 원작 PC판 추가 노벨 이식 도구(`EverMaiden-Original-PC-Extras.zip`), 개발용 소스 묶음(`EverMaiden-PC-Port-Source.zip`)은 모두 [GitHub 릴리스 페이지](https://github.com/sirecoymarsh/evermaiden-pc-port/releases)에서 내려받을 수 있습니다.

## 원작 PC 한글판에 콘솔 추가 시나리오 이식

오프라인 포팅 도구 ZIP(또는 이식 도구 단독 ZIP)을 모두 풀고 **원작 PC판 추가 노벨 이식.cmd**를 실행하세요. **포팅된 PC판에서 추출**을 선택하면 방금 만든 Windows판에서 자료를 가져옵니다. 소유한 스위치 ROM을 직접 지정할 수도 있습니다. 원작 PC 한글판 폴더와 자료 원본을 선택해 개인 패치를 만든 뒤 **개인 패치 적용**으로 설치하세요.

《조각을 이어 붙인 꿈》과 《무지의 지》를 원작 PC판에서 읽을 수 있고, 《악몽과 구제》에는 일본어 음성 31개가 추가됩니다. 기존 루크 엑스트라는 첫 번째 항목에 있습니다. 한글·일본어 네이티브 출력만 적용하거나 직전 설치 단계로 복원할 수도 있습니다. [원작 PC판 이식 사용법](pc-original/추가%20노벨%20사용법.md)

## 처음 만들 때

1. [GitHub 릴리스 페이지](https://github.com/sirecoymarsh/evermaiden-pc-port/releases)에서 최신 Windows용 오프라인 포팅 도구 ZIP을 내려받아 모두 풀고 **에버메이든 PC 포팅 만들기.cmd**를 실행합니다.
2. 원본 NSP, NSP 하나가 들어 있는 RAR·ZIP·7z, 또는 `exefs`와 `romfs`가 들어 있는 원본 추출 폴더를 선택합니다.
3. 새 설치 폴더를 지정합니다. 원본을 처음 추출할 때는 본인의 로컬 `prod.keys` 파일 경로를 입력합니다.
4. **한국어 UI와 영상**, **한국어 시나리오** 질문에서 각각 Enter를 누르면 메뉴·글꼴·시나리오·지도·알림과 한국어 오프닝 1편·엔딩 3편이 설치됩니다. 영상은 완성된 MP4를 바로 복사하므로 설치할 때 인코더나 전용 GPU가 필요하지 않습니다.
5. 완료되면 새 설치 폴더의 **evermaiden.exe**를 실행합니다.

| 사용 단계 | `prod.keys` 필요 여부 |
| --- | --- |
| NSP 또는 압축 파일에서 처음 추출 | 본인의 로컬 키 파일 필요 |
| 기존 `exefs`·`romfs` 추출본으로 포팅 | 필요 없음 |
| 완성한 Windows판 실행 | 필요 없음 |

## 개발용 소스

릴리스 페이지의 개발용 소스 ZIP에는 소스와 한국어 UI·영상·시나리오·지도 패치가 들어 있습니다. Git 체크아웃으로 작업할 때는 개발용 소스 ZIP의 `port-kit/korean-ui-pc.kpatch`를 체크아웃의 같은 경로에 복사하세요. 배포 묶음을 다시 만들 때에는 개발용 소스 ZIP의 `pc-original/python`도 같은 경로에 복사하세요.

## 이번 빌드의 변경 사항

- **런타임 안정성·입력 일괄 수정(fix4 + H-13 + D-1)**: Vulkan 리소스·오디오·스레드·포커스·입력 경계 안정화, 세이브 교체 중 파일 잠금(`ERROR_SHARING_VIOLATION`) 복구 및 임시 파일 정리(`H-13`), 이미 선택한 분기 위에 커서가 머무를 때에도 PC 숫자 키(`1`~`4`)로 남은 선택지를 바로 고를 수 있도록 수정(`D-1`)을 반영했습니다.
- **포팅 도구 보강(H-20 + L-05)**: 32비트 대신 공식 64비트 `xdelta3.exe`(3.2.2)와 `VCRUNTIME140.dll`을 동봉하고, ROM 입력 검증 및 경로 처리를 정비했습니다.
- **한국어 시나리오 보강**: `scr1100`·`scr4340`의 원작 PC v1.1 원문 수정 2행과 검수 보강 13행(총 15행)을 `korean-story-v1.kpatch`에 반영했습니다.
- **편의 기능 및 감상**: 음악·CG·장면 감상 가사 연동, `F1` 편의 기능 메뉴, 검수 모드 **처음 상태로 보기** 확인창, Windows 실행 파일·창 알루에트 아이콘을 포함합니다.

## 실행 검증

일본판 v0 추출본과 포팅 도구로 Windows판을 새로 빌드해 한국어 UI·영상 247개, 시나리오 183개, 지도 19개의 SHA-256 일치를 확인했습니다. 전체 5개 엔딩 루트 완주(50분 45초, 무오류), 세이브 잠금 복구(`H-13`), 64비트 `xdelta3` 패치 복원(`H-20`), 잠긴 선택지 위 숫자 키 분기 입력(`D-1`), 원작 PC판 추가 노벨 적용·복원을 모두 검증했습니다.

정적 재컴파일 기반과 서드파티 라이선스는 소스에 함께 보관합니다. [LASRecomp](https://github.com/peiikai/LASRecomp) · [프로젝트에 포함된 LASRecomp 라이선스](LICENSE-LASRecomp) · [hactool](https://github.com/SciresM/hactool) · [xdelta3](https://github.com/jmacd/xdelta)
