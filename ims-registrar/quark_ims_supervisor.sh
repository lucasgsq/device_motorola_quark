#!/system/bin/sh
set -eu
set -o pipefail

emit() {
    if [ "$mode" = --boot ]; then
        log -t QuarkImsBoot -p i "$*" || :
    else
        printf '%s\n' "$*"
    fi
}

retry_delay() {
    case "$1" in
        0|20|22) printf '%s\n' 3 ;;
        *) if [ "$2" -lt 60 ]; then
               delay=$(($2 * 2))
               [ "$delay" -le 60 ] || delay=60
               printf '%s\n' "$delay"
           else
               printf '%s\n' 60
           fi ;;
    esac
}

eligible() {
    [ "$(getprop sys.boot_completed)" = 1 ] &&
    [ "$(getprop gsm.sim.state)" = LOADED ] &&
    { [ "$(getprop gsm.network.type)" = LTE ] || iwlan_requested; }
}

wifi_enabled() {
    case "$(settings get global wifi_on 2>/dev/null)" in 1|2) return 0 ;; *) return 1 ;; esac
}

iwlan_requested() {
    wifi_enabled &&
    { case "$(getprop sys.quark.ims.voice_grant)" in *:2|*:3) true ;; *) false ;; esac; }
}

run_session() {
    entry=QuarkUsimRegister
    set -- "$subscription" --pcscf-announced --complete-qmi-aka
    if [ "$medium" = iwlan ]; then
        entry=QuarkIwlanIke
        set -- "$subscription"
        session_classpath="$classpath:/apex/com.android.ipsec/javalib/android.net.ipsec.ike.jar"
    else
        session_classpath="$classpath"
    fi
    {
        LD_LIBRARY_PATH=/vendor/lib:/system/lib "$identity" --poll 2>/dev/null |
            grep -m 1 -E '^USIM_INPUT [0-9]{15} [23]$'
        LD_LIBRARY_PATH=/vendor/lib:/system/lib "$dms" --pipe 2>/dev/null
    } |
        QUARK_IMS_SUBSCRIPTION="$subscription" QUARK_IMS_IWLAN_RETRY_DELAY="$iwlan_retry_delay" QUARK_IMS_PRODUCTION="$production" QUARK_IMS_CALL_BACKEND=1 QUARK_IMS_REGISTRATION_FEED=1 QUARK_IMS_REFRESH_TEST=1 \
        QUARK_IMS_QMI_HELPER="$aka" CLASSPATH="$session_classpath" /system/bin/app_process -Dquark.ike.uim_fallback=true /system/bin \
        "$entry" "$@" 2>/dev/null |
        awk '/^(IMS_IWLAN_BEARER_READY=1|IMS_REGISTRATION_REFRESH_RESPONSE=200 variant=fresh_offer|IMS_IWLAN_START_FAILED=[A-Za-z]+|SIP_PROTECTED_RESPONSE=[1-6][0-9][0-9]|IMS_REGISTRATION_FEED_RENEWED_LEASE=1|IMS_CALL_BACKEND_READY=[01]|IMS_SUBSCRIPTION_NOT_ELIGIBLE=1|IMS_BEARER_LOST=1|IMS_PCSCF_NO_USABLE_ADDRESS=1|IMS_PCSCF_EXACT_NOT_ANNOUNCED sip_payload_sent=0|IMS_IPSEC_CLEANUP=[01]|IMS_CALL_(INVITE_(SERVER_LEG=1|OTHER_SELECTOR=1|SERVER_TOTAL=[0-9]+|OTHER_SELECTOR_TOTAL=[0-9]+|REJECT=[A-Z_]+)|PHASE=(IDLE|INCOMING|DIALING|RINGING|ACTIVE|ENDED|FAILED)|RTP_(TX_OBSERVED|RX_PLAYED)=[01]|REMOTE_BYE=1|LOCAL_BYE_(SENT=1|RESPONSE=[1-6][0-9]{2}|TIMEOUT=1)|BYE_(MATCHED_BRANCH=1|UNMATCHED_BRANCH=1|SECURITY_VERIFY=[01]))|IMS_MO_INVITE_(SENT=1|RESPONSE=[1-6][0-9]{2})|IMS_AUDIO_PLAYBACK rate=[0-9]+ buffer_frames=[0-9]+|IMS_AUDIO_PLAYBACK_QUEUE peak_ms=[0-9]+ underruns=[0-9]+|IMS_AKA_RESYNC_SENT=1|USIM_AKA_RESPONSE=(success|absent|invalid|synchronization_failure))$/ { print; fflush() }' |
        while IFS= read -r status; do
            emit "$status"
        done
}

mode=${1:---run}
[ "$(id -u)" = 0 ] || exit 2
[ "$(getprop ro.quark.ims.enabled)" = 1 ] || exit 2
case "$(getprop ro.product.device)" in
    quark|quark_*|lineage_quark|lineage_quark_*) ;;
    *) exit 2 ;;
esac

classpath=/system/framework/quark-ims-registrar.jar
identity=/vendor/bin/quark_ims_uim_identity
aka=/vendor/bin/quark_ims_uim_aka
dms=/vendor/bin/quark_ims_dms_identity
production=1
case "$mode" in
    --run|--boot) [ "$#" -le 1 ] || exit 2 ;;
    *) exit 2 ;;
esac

[ -r "$classpath" ] && [ -x "$identity" ] && [ -x "$aka" ] && [ -x "$dms" ] || exit 2
delay=3
attempt=0
waiting=0
while [ "$(getprop ro.quark.ims.enabled)" = 1 ]; do
    if ! eligible; then
        if [ "$waiting" = 0 ]; then
            emit "IMS_SUPERVISOR_WAITING_FOR_LTE=1"
            waiting=1
        fi
        sleep 3
        continue
    fi
    waiting=0
    if ! subscription=$(settings get global multi_sim_data_call 2>/dev/null); then
        sleep 3
        continue
    fi
    case "$subscription" in
        ''|*[!0-9]*) sleep 3; continue ;;
    esac
    if [ "$attempt" = 0 ] && wifi_enabled; then
        # ImsService can attach after late_start. Give its IWLAN grant a chance
        # to arrive before starting the persistent LTE session.
        grace=0
        until iwlan_requested || [ "$grace" -ge 15 ] || ! wifi_enabled; do
            grace=$((grace+1))
            sleep 1
        done
    fi
    attempt=$((attempt + 1))
    emit "IMS_SUPERVISOR_ATTEMPT=$attempt"
    result=0
    iwlan_retry_delay=0
    if iwlan_requested; then
        medium=iwlan
        run_session || result=$?
        if [ "$result" -ne 0 ]; then
            emit "IMS_IWLAN_SESSION_ENDED=$result"
            # A tunnel loss can retry as soon as Wi-Fi is stable. Other
            # failures get a cooldown to avoid cycling cellular voice.
            if [ "$result" -ne 20 ]; then iwlan_retry_delay=60; fi
        fi
    fi
    if [ "$(getprop gsm.network.type)" = LTE ]; then
        medium=lte
        run_session || result=$?
    fi
    emit "IMS_SUPERVISOR_RESULT=$result"
    delay=$(retry_delay "$result" "$delay")
    sleep "$delay"
done
