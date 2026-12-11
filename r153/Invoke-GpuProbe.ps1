function Invoke-GpuProbe {
    param([string]$Exe,[string[]]$Arguments,[string]$Directory,[int]$Timeout=180000)
    $info=New-Object System.Diagnostics.ProcessStartInfo
    $info.FileName=$Exe
    $info.Arguments=($Arguments -join ' ')
    $info.WorkingDirectory=$Directory
    $info.UseShellExecute=$false
    $info.RedirectStandardOutput=$true
    $info.RedirectStandardError=$true
    $info.CreateNoWindow=$true
    $process=New-Object System.Diagnostics.Process
    $process.StartInfo=$info
    try{
        if(!$process.Start()){throw 'Process could not start'}
        $null=$process.Handle
        $stdout=$process.StandardOutput.ReadToEndAsync()
        $stderr=$process.StandardError.ReadToEndAsync()
        if(!$process.WaitForExit($Timeout)){
            try{$process.Kill()}catch{}
            $null=$process.WaitForExit(5000)
            throw 'GPU diagnostic process timed out'
        }
        $code=[int]$process.ExitCode
        if(!$stdout.Wait(10000) -or !$stderr.Wait(10000)){throw 'Diagnostic output stream did not close'}
        [pscustomobject]@{ExitCode=$code;Stdout=$stdout.Result;Stderr=$stderr.Result}
    }finally{$process.Dispose()}
}
