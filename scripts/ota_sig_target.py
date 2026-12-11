# OTA_SIG_TARGET is the env name a manifest signature names (extends skips ${this.__env__}).
# custom_ota_sig_dev = yes adds OTA_SIG_DEV_ALLOWED, without it OTA_SIG_DEV_MODE does not compile.
Import("env")

env.Append(CPPDEFINES=[("OTA_SIG_TARGET", env.StringifyMacro(env["PIOENV"]))])
if env.GetProjectOption("custom_ota_sig_dev", "no") == "yes":
    env.Append(CPPDEFINES=["OTA_SIG_DEV_ALLOWED"])
