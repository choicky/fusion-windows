@{
    MeasurementBenchmark = 'r53_overhead.exe'
    RefreshBenchmark = 'r75_candidate_bench.exe'
    Fixtures = @{
        Stage4aPipe = 'FUSION_STAGE4A_INTEGRATION_PIPE'
        Stage4aSkip = 'FUSION_STAGE4A_SKIP_INTEGRATION'
        Stage4aCustomProfile = 'FUSION_STAGE4A_CUSTOM_PROFILE'
        Stage4aPunctuationComment = 'FUSION_STAGE4A_PUNCTUATION_COMMENT'
        Stage4bSkip = 'FUSION_STAGE4B_SKIP_HOST_PROCESS'
        NativeSettings = 'FUSION_TEST_SETTINGS_PROFILE'
        NativePunctuation = 'FUSION_TEST_PUNCTUATION_PROFILE'
        NativeQuickPhrase = 'FUSION_TEST_QUICKPHRASE_PROFILE'
        CorePipe = 'FUSION_SETTINGS_TEST_PIPE'
        CoreProfile = 'FUSION_SETTINGS_GLOBAL_PROFILE'
        CoreGlobalExpect = 'FUSION_SETTINGS_GLOBAL_EXPECT'
        CorePresentationExpect = 'FUSION_SETTINGS_PRESENTATION_EXPECT'
        CorePunctuationExpect = 'FUSION_SETTINGS_PUNCTUATION_EXPECT'
        CorePhraseFallback = 'FUSION_SETTINGS_PHRASE_FALLBACK'
    }
    Tray = @{
        Automatic = 'Automatic'
        Reason = 'Reason'
        ObservedPid = 'ObservedPid'
    }
    Installer = @{
        StaleTsfReportParameter = 'StaleTsfReportPath'
        StaleTsfReportFormat = 'UTF8-NOBOM CRLF TAB NAME PID SESSION VERSION_DIR'
        StaleTsfReportRow = '{0}`t{1}`t{2}`t{3}'
    }
    # Mirrors the Host definitions checked by check-name-contract.ps1.
    Host = @{
        PipeArgument = '--pipe-name'
        StopScopeArgument = '--stop-event-scope'
        PipePrefix = '\\.\pipe\'
        StopEventPrefix = 'Local\FusionHost-stop-'
    }
}
