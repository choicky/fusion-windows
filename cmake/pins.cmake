# The fcitx5, LibIME, addons and dictionary release pins must equal fusion-controller docs/ROADMAP.md,
# section Shared engine pin set. No test checks cross-repository equality.
# Compare the shared engine and dictionary release fields in every PR that changes these pins.
set(FUSION_FCITX5_COMMIT "a7f2528773ebfec98a20c49b6eea2333110b1c88")
set(FUSION_CHINESE_ADDONS_COMMIT "051c59475a6d74837ac454b5d6be8410da822146")
set(FUSION_LIBIME_COMMIT "171edcf137001e8eb8274f53ec010058cda70b09")
set(FUSION_VCPKG_COMMIT "20ceb8adbf0504d4b0d5e4058a32f9d4fc896391")
set(FUSION_DICTIONARY_RELEASE "dictionary-v1.1.1")
set(FUSION_DICTIONARY_INDEX_SHA256 "6b837eb57f1f8059ce1f85ccb97c2ed3681d3cc4242e95b37e55cbac476e9a6e")
set(FUSION_DICTIONARY_SUMS_SHA256 "f98d13f6dc7b85a0d0b573db64bcf9e7523b05ff9408f9d7bb7ccf481035c98f")
