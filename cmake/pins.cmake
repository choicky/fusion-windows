# The fcitx5, LibIME, addons and dictionary release pins must equal fusion-controller docs/ROADMAP.md,
# section Shared engine pin set. No test checks cross-repository equality.
# Compare the shared engine and dictionary release fields in every PR that changes these pins.
set(FUSION_FCITX5_COMMIT "a7f2528773ebfec98a20c49b6eea2333110b1c88")
set(FUSION_CHINESE_ADDONS_COMMIT "051c59475a6d74837ac454b5d6be8410da822146")
set(FUSION_LIBIME_COMMIT "171edcf137001e8eb8274f53ec010058cda70b09")
set(FUSION_VCPKG_COMMIT "20ceb8adbf0504d4b0d5e4058a32f9d4fc896391")
set(FUSION_DICTIONARY_REPOSITORY "choicky/fusion-dictionaries")
set(FUSION_DICTIONARY_RELEASE "dictionary-v2.0.0")
set(FUSION_DICTIONARY_INDEX_SHA256 "cdd8fdb7d944f557c33fdc0c5e2d54ee552d5c027a620692da24bccb895e4847")
