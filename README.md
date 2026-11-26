# 에버메이든 PC 포팅 도구

소장한 에버메이든 Switch 일본판 v0에서 한국어 Windows x64판을 만듭니다. 오프라인 도구에 Python, 컴파일러, 한국어 패치가 함께 들어 있습니다. 게임을 실행할 PC에는 x86-64-v3 지원 CPU와 Vulkan 그래픽 드라이버가 필요합니다.

[Windows용 포팅 도구 다운로드](https://github.com/sirecoymarsh/evermaiden-pc-port/releases/latest/download/EverMaiden-PC-Port-Windows-x64.zip) · [릴리스 및 SHA-256](https://github.com/sirecoymarsh/evermaiden-pc-port/releases/latest) · [상세 사용법](port-kit/사용법.md)

## 처음 만들 때

1. Windows용 포팅 도구 ZIP을 모두 풀고 **에버메이든 PC 포팅 만들기.cmd**를 실행합니다.
2. 원본 NSP, NSP 하나가 들어 있는 RAR·ZIP·7z, 또는 `exefs`와 `romfs`가 들어 있는 원본 추출 폴더를 선택합니다.
3. 새 설치 폴더를 지정합니다. 원본을 처음 추출할 때는 본인의 로컬 `prod.keys` 파일 경로를 입력합니다.
4. **한국어 UI와 영상**, **한국어 시나리오** 질문에서 각각 Enter를 누르면 메뉴·글꼴·영상 자막·시나리오·지도·알림이 함께 설치됩니다.
5. 완료되면 새 설치 폴더의 **evermaiden.exe**를 실행합니다.

| 사용 단계 | `prod.keys` 필요 여부 |
| --- | --- |
| NSP 또는 압축 파일에서 처음 추출 | 본인의 로컬 키 파일 필요 |
| 기존 `exefs`·`romfs` 추출본으로 포팅 | 필요 없음 |
| 완성한 Windows판 실행 | 필요 없음 |

## 개발용 소스

전체 소스와 세 종류의 한국어 차분은 개발용 ZIP에 들어 있습니다. Git 체크아웃으로 작업할 때는 개발용 ZIP의 `port-kit/korean-ui-v1.kpatch`를 체크아웃의 같은 경로에 복사하세요. [개발용 소스 ZIP](https://github.com/sirecoymarsh/evermaiden-pc-port/releases/latest/download/EverMaiden-PC-Port-Source.zip)

## 실행 검증

일본판 v0 원본 RAR에서 추출·컴파일 캐시 없이 Windows판을 생성했습니다. ExeFS 5개와 RomFS 13,191개를 검증했고, 한국어 파일 449개가 검수한 설치본과 바이트 단위로 일치했습니다. 새 실행 파일에서 일반 저장과 재실행 후 불러오기, 검수 모드의 EX 시나리오 4편 표시와 첫 이야기 진입, 감상실에서 한국어 자막이 들어간 첫 엔딩의 자연 종료를 확인했습니다.

정적 재컴파일 기반과 서드파티 라이선스는 소스에 함께 보관합니다. [LASRecomp](https://github.com/peiikai/LASRecomp) · [프로젝트에 포함된 LASRecomp 라이선스](LICENSE-LASRecomp) · [hactool](https://github.com/SciresM/hactool) · [xdelta3](https://github.com/jmacd/xdelta)
