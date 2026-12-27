/*
Copyright 2011-2026 Frederic Langlet
Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
you may obtain a copy of the License at

                http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
*/

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include "TextCodec.hpp"
#include "../Global.hpp"
#include "../Magic.hpp"
#include "../util/strings.hpp"

using namespace kanzi;
using namespace std;


const int TextCodec::MAX_DICT_SIZE = 1 << 19; // must be less than 1<<24
const int TextCodec::MAX_WORD_LENGTH = 31; // must be less than 128
const int TextCodec::MIN_BLOCK_SIZE = 1024;
const int TextCodec::MAX_BLOCK_SIZE = 1 << 30; // 1 GB
const kanzi::byte TextCodec::ESCAPE_TOKEN1 = kanzi::byte(0x0F); // dictionary word preceded by space symbol
const kanzi::byte TextCodec::ESCAPE_TOKEN2 = kanzi::byte(0x0E); // toggle upper/lower case of first word char
const kanzi::byte TextCodec::MASK_1F = kanzi::byte(0x1F);
const kanzi::byte TextCodec::MASK_3F = kanzi::byte(0x3F);
const kanzi::byte TextCodec::MASK_20 = kanzi::byte(0x20);
const kanzi::byte TextCodec::MASK_40 = kanzi::byte(0x40);
const kanzi::byte TextCodec::MASK_80 = kanzi::byte(0x80);
const kanzi::byte TextCodec::MASK_FLIP_CASE = kanzi::byte(0x80);
const int TextCodec::HASH1 = 0x7FEB352D;
const int TextCodec::HASH2 = 0x846CA68B;
const kanzi::byte TextCodec::CR = kanzi::byte(0x0D);
const kanzi::byte TextCodec::LF = kanzi::byte(0x0A);
const kanzi::byte TextCodec::SP = kanzi::byte(0x20);
const int TextCodec::THRESHOLD1 = 128;
const int TextCodec::THRESHOLD2 = TextCodec::THRESHOLD1 * TextCodec::THRESHOLD1;
const int TextCodec::THRESHOLD3 = 64;
const int TextCodec::THRESHOLD4 = TextCodec::THRESHOLD3 * 128;
const int TextCodec::LOG_HASHES_SIZE = 13; // 32 KB
const kanzi::byte TextCodec::MASK_NOT_TEXT = kanzi::byte(0x80);
const kanzi::byte TextCodec::MASK_CRLF = kanzi::byte(0x40);
const kanzi::byte TextCodec::MASK_ELIDE_LIT_SPACE = kanzi::byte(0x20);
const kanzi::byte TextCodec::MASK_TEXT_CODEC = kanzi::byte(0x10);
const kanzi::byte TextCodec::MASK_DT = kanzi::byte(0x0F);
const int TextCodec::MASK_LENGTH = 0x0007FFFF; // 19-bit dictionary index

// Ranked dictionary index thresholds for TextCodec2:
// - 1-byte indices (0x81..0xBF): 63 entries (0x80 is reserved for case flip).
// - 2-byte indices: 8192 entries (0xC0..0xDF) in v7, or 14336 entries (0xC0..0xF7) in v8.
// - 3-byte indices: start at 63 + 8192 = 8255 (0xF0..0xFF) in v7, or 63 + 14336 = 14399 (0xF8..0xFF) in v8.
static const int V7_INDEX_THRESHOLD2 = 63;
static const int V7_INDEX_THRESHOLD3 = 8255;
static const int V8_INDEX_THRESHOLD3 = 14399;
static const kanzi::byte ESCAPE_2B_TOKEN1 = kanzi::byte(0x1F);
static const kanzi::byte ESCAPE_2B_TOKEN2 = kanzi::byte(0x1E);
static const kanzi::byte ESCAPE_3B_TOKEN1 = kanzi::byte(0x1D);
static const kanzi::byte ESCAPE_3B_TOKEN2 = kanzi::byte(0x1C);



// 1024 of the most common English words with at least 2 chars.
char TextCodec::DICT_EN_1024[] =
"TheBeAndOfInToWithItThatForYouHeHaveOnSaidSayAtButWeByHadTheyAsW\
ouldWhoOrCanMayDoThisWasIsMuchAnyFromNotSheWhatTheirWhichGetGive\
HasAreHimHerComeMyOurWereWillSomeBecauseThereThroughTellWhenWork\
ThemYetUpOwnOutIntoJustCouldOverOldThinkDayWayThanLikeOtherHowTh\
enItsPeopleTwoMoreTheseBeenNowWantFirstNewUseSeeTimeManManyThing\
MakeHereWellOnlyHisVeryAfterWithoutAnotherNoAllBelieveBeforeOffT\
houghSoAgainstWhileLastTooDownTodaySameBackTakeEachDifferentWher\
eBetweenThoseEvenSeenUnderAboutOneAlsoFactMustActuallyPreventExp\
ectContainConcernIfSchoolYearGoingCannotDueEverTowardGirlFirmGla\
ssGasKeepWorldStillWentShouldSpendStageDoctorMightJobGoContinueE\
veryoneNeverAnswerFewMeanDifferenceTendNeedLeaveTryNiceHoldSomet\
hingAskWarmLipCoverIssueHappenTurnLookSureDiscoverFightMadDirect\
ionAgreeSomeoneFailRespectNoticeChoiceBeginThreeSystemLevelFeelM\
eetCompanyBoxShowPlayLiveLetterEggNumberOpenProblemFatHandMeasur\
eQuestionCallRememberCertainPutNextChairStartRunRaiseGoalReallyH\
omeTeaCandidateMoneyBusinessYoungGoodCourtFindKnowKindHelpNightC\
hildLotYourUsEyeYesWordBitVanMonthHalfLowMillionHighOrganization\
RedGreenBlueWhiteBlackYourselfEightBothLittleHouseLetDespiteProv\
ideServiceHimselfFriendDescribeFatherDevelopmentAwayKillTripHour\
GameOftenPlantPlaceEndAmongSinceStandDesignParticularSuddenlyMem\
berPayLawBookSilenceAlmostIncludeAgainEitherToolFourOnceLeastExp\
lainIdentifyUntilSiteMinuteCoupleWeekMatterBringDetailInformatio\
nNothingAnythingEverythingAgoLeadSometimesUnderstandWhetherNatur\
eTogetherFollowParentStopIndeedDifficultPublicAlreadySpeakMainta\
inRemainHearAllowMediaOfficeBenefitDoorHugPersonLaterDuringWarHi\
storyArgueWithinSetArticleStationMorningWalkEventWinChooseBehavi\
orShootFireFoodTitleAroundAirTeacherGapSubjectEnoughProveAcrossA\
lthoughHeadFootSecondBoyMainLieAbleCivilTableLoveProcessOfferStu\
dentConsiderAppearStudyBuyNearlyHumanEvidenceTextMethodIncluding\
SendRealizeSenseBuildControlAudienceSeveralCutCollegeInterestSuc\
cessSpecialRiskExperienceBehindBetterResultTreatFiveRelationship\
AnimalImproveHairStayTopReducePerhapsLateWriterPickElseSignifica\
ntChanceHotelGeneralRockRequireAlongFitThemselvesReportCondition\
ReachTruthEffortDecideRateEducationForceGardenDrugLeaderVoiceQui\
teWholeSeemMindFinallySirReturnFreeStoryRespondPushAccordingBrot\
herLearnSonHopeDevelopFeelingReadCarryDiseaseRoadVariousBallCase\
OperationCloseVisitReceiveBuildingValueResearchFullModelJoinSeas\
onKnownDirectorPositionPlayerSportErrorRecordRowDataPaperTheoryS\
paceEveryFormSupportActionOfficialWhoseIdeaHappyHeartBestTeamPro\
jectHitBaseRepresentTownPullBusMapDryMomCatDadRoomSmileFieldImpa\
ctFundLargeDogHugePrepareEnvironmentalProduceHerselfTeachOilSuch\
SituationTieCostIndustrySkinStreetImageItselfPhonePriceWearMostS\
unSoonClearPracticePieceWaitRecentImportantProductLeftWallSeries\
NewsShareMovieKidNorSimplyWifeOntoCatchMyselfFineComputerSongAtt\
entionDrawFilmRepublicanSecurityScoreTestStockPositiveCauseCentu\
ryWindowMemoryExistListenStraightCultureBillionFormerDecisionEne\
rgyMoveSummerWonderRelateAvailableLineLikelyOutsideShotShortCoun\
tryRoleAreaSingleRuleDaughterMarketIndicatePresentLandCampaignMa\
terialPopulationEconomyMedicalHospitalChurchGroundThousandAuthor\
ityInsteadRecentlyFutureWrongInvolveLifeHeightIncreaseRightBankC\
ulturalCertainlyWestExecutiveBoardSeekLongOfficerStatementRestBa\
yDealWorkerResourceThrowForwardPolicyScienceEyesBedItemWeaponFil\
lPlanMilitaryGunHotHeatAddressColdFocusForeignTreatmentBloodUpon\
CourseThirdWatchAffectEarlyStoreThusSoundEverywhereBabyAdministr\
ationMouthPageEnterProbablyPointSeatNaturalRaceFarChallengePassA\
pplyMailUsuallyMixToughClearlyGrowFactorStateLocalGuyEastSaveSou\
thSceneMotherCareerQuicklyCentralFaceIceAboveBeyondPictureNetwor\
kManagementIndividualWomanSizeSpeedBusySeriousOccurAddReadySignC\
ollectionListApproachChargeQualityPressureVoteNotePartRealWebCur\
rentDetermineTrueSadWhateverBreakWorryCupParticularlyAmountAbili\
tyEatRecognizeSitCharacterSomebodyLossDegreeEffectAttackStaffMid\
dleTelevisionWhyLegalCapitalTradeElectionEverybodyDropMajorViewS\
tandardBillEmployeeDiscussionOpportunityAnalysisTenSuggestLawyer\
HusbandSectionBecomeSkillSisterStyleCrimeProgramCompareCapMissBa\
dSortTrainingEasyNearRegionStrategyPurposePerformTechnologyEcono\
micBudgetExampleCheckEnvironmentDoneDarkTermRatherLaughGuessCarL\
owerHangPastSocialForgetHundredRemoveManagerEnjoyExactlyDieFinal\
MaybeHealthFloorChangeAmericanPoorFunEstablishTrialSpringDinnerB\
igThankProtectAvoidImagineTonightStarArmFinishMusicOwnerCryArtPr\
ivateOthersSimplePopularReflectEspeciallySmallLightMessageStepKe\
yPeaceProgressMadeSideGreatFixInterviewManageNationalFishLoseCam\
eraDiscussEqualWeightPerformanceSevenWaterProductionPersonalCell\
PowerEveningColorInsideBarUnitLessAdultWideRangeMentionDeepEdgeS\
trongHardTroubleNecessarySafeCommonFearFamilySeaDreamConferenceR\
eplyPropertyMeetingAlwaysStuffAgencyDeathGrowthSellSoldierActHea\
vyWetBagMarriageDeadSingRiseDecadeWhomFigurePoliceBodyMachineCat\
egoryAheadFrontCareOrderRealityPartnerYardBeatViolenceTotalDefen\
seWriteConsumerCenterGroupThoughtModernTaskCoachReasonAgeFingerS\
pecificConnectionWishResponsePrettyMovementCardLogNumberSumTreeE\
ntireCitizenThroughoutPetSimilarVictimNewspaperThreatClassShakeS\
ourceAccountPainFallRichPossibleAcceptSolidTravelTalkSaidCreateN\
onePlentyPeriodDefineNormalRevealDrinkAuthorServeNameMomentAgent\
DocumentActivityAnywayAfraidTypeActiveTrainInterestingRadioDange\
rGenerationLeafCopyMatchClaimAnyoneSoftwarePartyDeviceCodeLangua\
geLinkHoweverConfirmCommentCityAnywhereSomewhereDebateDriveHighe\
rBeautifulOnlineFanPriorityTraditionalSixUnited"
// 16-byte NUL guard so 8/16-byte inline word copies from the static dictionary never over-read.
"\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0";


DictEntry TextCodec::STATIC_DICTIONARY[1024] = {};
int8 TextCodec::CHAR_TYPE[256] = {};
const bool TextCodec::INIT = TextCodec::init(TextCodec::CHAR_TYPE);
const int TextCodec::STATIC_DICT_WORDS = TextCodec::createDictionary(DICT_EN_1024, sizeof(DICT_EN_1024) - 16, STATIC_DICTIONARY, 1024, 0);

bool TextCodec::init(int8 cType[256])
{
    for (int i = 0; i < 256; i++) {
        if ((i >= ' ') && (i <= '/')) // [ !"#$%&'()*+,-./]
            cType[i] = 1;
        else if ((i >= ':') && (i <= '?')) // [:;<=>?]
            cType[i] = 1;
        else {
            switch (i) {
            case '\n':
            case '\r':
            case '\t':
            case '_':
            case '|':
            case '{':
            case '}':
            case '[':
            case ']':
                cType[i] = 1;
                break;
            default:
                cType[i] = (isUpperCase(byte(i)) || isLowerCase(byte(i))) == true ? 0 : -1;
            }
        }
    }

    return true;
}

// Create dictionary from array of words
int TextCodec::createDictionary(char words[], int dictSize, DictEntry dict[], int maxWords, int startWord)
{
    int delimAnchor = 0;
    int nbWords = startWord;
    byte* src = reinterpret_cast<byte*>(words);

    for (int i = 0; ((i < dictSize) && (nbWords < maxWords)); i++) {
        if (isText(src[i]) == false)
            continue;

        if (isUpperCase(src[i])) {
            if (i > delimAnchor) {
                const int length = i - delimAnchor;
                const uint h = computeWordHash(&src[delimAnchor], length);
                dict[nbWords] = DictEntry(&src[delimAnchor], h, nbWords, length);
                nbWords++;
                delimAnchor = i;
            }

            src[i] ^= byte(0x20);
        }
    }

    if (nbWords < maxWords) {
        const int length = dictSize - 1 - delimAnchor;
        const uint h = computeWordHash(&src[delimAnchor], length);
        dict[nbWords] = DictEntry(&src[delimAnchor], h, nbWords, length);
        nbWords++;
    }

    return nbWords;
}

// Analyze the block and return an 8-bit status (see MASK flags constants)
// The goal is to detect text data amenable to pre-processing.
byte TextCodec::computeStats(const byte block[], int count, uint freqs0[], bool strict)
{
    if ((strict == false) && (Magic::getType(block) != Magic::NO_MAGIC)) {
        // This is going to fail if the block is not the first of the file.
        // But this is a cheap test, good enough for fast mode.
        return TextCodec::MASK_NOT_TEXT;
    }

    Global::computeHistogram(block, count, freqs0);

    // Reject simple alphabets before the text heuristic. Ignore line
    // whitespace so wrapped DNA, Base64, and numeric data are detected too.
    uint freqsSimple[256];
    memcpy(&freqsSimple[0], &freqs0[0], sizeof(freqsSimple));
    const int nbWhitespace = freqsSimple[' '] + freqsSimple['\t'] +
                             freqsSimple['\n'] + freqsSimple['\r'];
    const int simpleCount = count - nbWhitespace;
    freqsSimple[' '] = 0;
    freqsSimple['\t'] = 0;
    freqsSimple['\n'] = 0;
    freqsSimple['\r'] = 0;
    const Global::DataType simpleType = Global::detectSimpleType(simpleCount, freqsSimple);

    if (simpleType != Global::UNDEFINED)
        return TextCodec::MASK_NOT_TEXT | byte(simpleType);

    const int cr = int(CR);
    const int lf = int(LF);
    int nbTextChars = freqs0[cr] + freqs0[lf];
    int nbASCII = 0;

    for (int i = 0; i < 128; i++) {
        if (isText(byte(i)) == true)
            nbTextChars += freqs0[i];

        nbASCII += freqs0[i];
    }

    // Not text (crude thresholds)
    const int nbBinChars = count - nbASCII;
    bool notText = nbBinChars > (count >> 2);

    if (notText == false) {
        notText = nbTextChars < (count >> 2);

        if (strict == true) {
            notText |= ((freqs0[0] >= uint(count / 100)) || ((nbASCII / 95) < (count / 100)));
        } else {
            notText |= (freqs0[32] < uint(count / 50));
        }
    }

    const uint8* data = reinterpret_cast<const uint8*>(&block[0]);

    if (notText == true) {
        Global::DataType dt = Global::detectSimpleType(count, freqs0);

        if (dt != Global::UNDEFINED)
            return TextCodec::MASK_NOT_TEXT | byte(dt);

        // Check 1-byte UTF-8 rules before allocating the 256 KiB pair frequency table.
        uint sum = freqs0[0xC0] + freqs0[0xC1];

        for (int i = 0xF5; i <= 0xFF; i++)
            sum += freqs0[i];

        uint sum2 = 0;

        for (int i = 0x80; i <= 0xBF; i++)
            sum2 += freqs0[i];

        if ((sum != 0) || (sum2 < uint(count / 8)))
            return TextCodec::MASK_NOT_TEXT;

        uint* freqs1 = new uint[65536];
        memset(&freqs1[0], 0, 65536 * sizeof(uint));
        uint8 prv = 0;

        for (int i = 0; i < count; i++) {
            freqs1[(prv * 256) + data[i]]++;
            prv = data[i];
        }

        const byte res = detectType(freqs0, freqs1, count);
        delete[] freqs1;
        return res;
    }

    byte res = byte(0);

    // Check CR+LF matches without allocating a 256 KiB pair frequency table.
    if ((freqs0[cr] != 0) && (freqs0[cr] == freqs0[lf])) {
        if ((data[0] != lf) && (data[count - 1] != cr)) {
            bool isCrlf = true;
            const uint8* p = data;
            const uint8* end = data + count - 1;

            while (p < end) {
                p = static_cast<const uint8*>(memchr(p, cr, size_t(end - p)));

                if (p == nullptr)
                    break;

                if (p[1] != lf) {
                    isCrlf = false;
                    break;
                }

                p += 2;
            }

            if (isCrlf == true)
                res |= TextCodec::MASK_CRLF;
        }
    }

    return res;
}

byte TextCodec::detectType(const uint freqs0[], const uint freqs1[], int count) {
    Global::DataType dt = Global::detectSimpleType(count, freqs0);

    if (dt != Global::UNDEFINED)
       return TextCodec::MASK_NOT_TEXT | byte(dt);

    // Valid UTF-8 sequences
    // See Unicode 16 Standard - UTF-8 Table 3.7
    // U+0000..U+007F          00..7F
    // U+0080..U+07FF          C2..DF 80..BF
    // U+0800..U+0FFF          E0 A0..BF 80..BF
    // U+1000..U+CFFF          E1..EC 80..BF 80..BF
    // U+D000..U+D7FF          ED 80..9F 80..BF 80..BF
    // U+E000..U+FFFF          EE..EF 80..BF 80..BF
    // U+10000..U+3FFFF        F0 90..BF 80..BF 80..BF
    // U+40000..U+FFFFF        F1..F3 80..BF 80..BF 80..BF
    // U+100000..U+10FFFF      F4 80..8F 80..BF 80..BF

    // Check rules for 1 byte
    uint sum = freqs0[0xC0] + freqs0[0xC1];
    uint sum2 = 0;
    bool res = true;

    for (int i = 0xF5; i <= 0xFF; i++)
        sum += freqs0[i];

    if (sum != 0) {
        res = false;
        goto end;
    }

    // Check rules for first 2 bytes
    for (int i = 0; i < 256; i++) {
        // Exclude < 0xE0A0 || > 0xE0BF
        if ((i < 0xA0) || (i > 0xBF))
            sum += freqs1[0xE0 * 256 + i];

        // Exclude < 0xED80 || > 0xEDE9F
        if ((i < 0x80) || (i > 0x9F))
            sum += freqs1[0xED * 256 + i];

        // Exclude < 0xF090 || > 0xF0BF
        if ((i < 0x90) || (i > 0xBF))
            sum += freqs1[0xF0 * 256 + i];

        // Exclude < 0xF480 || > 0xF48F
        if ((i < 0x80) || (i > 0x8F))
            sum += freqs1[0xF4 * 256 + i];

        if ((i < 0x80) || (i > 0xBF)) {
            // Exclude < 0x??80 || > 0x??BF with ?? in [C2..DF]
            for (int j = 0xC2; j <= 0xDF; j++)
                sum += freqs1[j * 256 + i];

            // Exclude < 0x??80 || > 0x??BF with ?? in [E1..EC]
            for (int j = 0xE1; j <= 0xEC; j++)
                sum += freqs1[j * 256 + i];

            // Exclude < 0x??80 || > 0x??BF with ?? in [F1..F3]
            sum += freqs1[0xF1 * 256 + i];
            sum += freqs1[0xF2 * 256 + i];
            sum += freqs1[0xF3 * 256 + i];

            // Exclude < 0xEE80 || > 0xEEBF
            sum += freqs1[0xEE * 256 + i];

            // Exclude < 0xEF80 || > 0xEFBF
            sum += freqs1[0xEF * 256 + i];
        }
        else {
            // Count non-primary bytes
            sum2 += freqs0[i];
        }

        if (sum != 0) {
            res = false;
            break;
        }
    }

end:
    // Ad-hoc threshold
    res &= (sum2 >= uint(count / 8));
    return res == true ? TextCodec::MASK_NOT_TEXT | byte(Global::UTF8) : TextCodec::MASK_NOT_TEXT;
}


TextCodec::TextCodec()
{
    _delegate = nullptr;
    _pCtx = nullptr;
    _encodingType = 0;
    _bsVersion = 8;
    setEncodingType(1);
}

TextCodec::TextCodec(Context& ctx)
{
    _delegate = nullptr;
    _pCtx = &ctx;
    _encodingType = 0;
    _bsVersion = ctx.getInt("bsVersion", 8);
    setEncodingType(ctx.getInt("textcodec", 1));
}

void TextCodec::setEncodingType(int encodingType)
{
    if ((_delegate != nullptr) && (_encodingType == encodingType))
        return;

    delete _delegate;
    _encodingType = encodingType;
    _delegate = (encodingType == 1) ?
        static_cast<Transform<byte>*>(_pCtx == nullptr ? static_cast<Transform<byte>*>(new TextCodec1()) : static_cast<Transform<byte>*>(new TextCodec1(*_pCtx))) :
        static_cast<Transform<byte>*>(_pCtx == nullptr ? static_cast<Transform<byte>*>(new TextCodec2()) : static_cast<Transform<byte>*>(new TextCodec2(*_pCtx)));
}

bool TextCodec::forward(SliceArray<byte>& input, SliceArray<byte>& output, int count)
{
    if (count == 0)
        return true;

    if ((count < MIN_BLOCK_SIZE) || (count > MAX_BLOCK_SIZE))
        return false;

    if (!SliceArray<byte>::isValid(input))
       throw invalid_argument("TextCodec: Invalid input block");

    if (!SliceArray<byte>::isValid(output))
        throw invalid_argument("TextCodec: Invalid output block");

    if (input._array == output._array)
        return false;

    if ((count > input._length - input._index) ||
        (output._length - output._index < getMaxEncodedLength(count)))
        return false;

    const int dstIdx = output._index;
    const bool res = _delegate->forward(input, output, count);

    if ((res == true) && (_bsVersion >= 7)) {
        if (_encodingType == 1)
            output._array[dstIdx] &= ~TextCodec::MASK_TEXT_CODEC;
        else
            output._array[dstIdx] |= TextCodec::MASK_TEXT_CODEC;
    }

    return res;
}

bool TextCodec::inverse(SliceArray<byte>& input, SliceArray<byte>& output, int count)
{
    if (count == 0)
        return true;

    if (count > MAX_BLOCK_SIZE) // ! no min
        return false;

    if (!SliceArray<byte>::isValid(input))
        throw invalid_argument("TextCodec: Invalid input block");

    if (!SliceArray<byte>::isValid(output))
        throw invalid_argument("TextCodec: Invalid output block");

    if (input._array == output._array)
        return false;

    if ((count < 2) || (count > input._length - input._index))
        return false;

    // Since bsVersion 7, the transform header stores which TextCodec variant
    // produced the bitstream, so switch delegate before decoding payload bytes.
    if (_bsVersion >= 7) {
        const int encodingType = ((input._array[input._index] & TextCodec::MASK_TEXT_CODEC) == byte(0)) ? 1 : 2;
        setEncodingType(encodingType);
    }

    return _delegate->inverse(input, output, count);
}

TextCodec1::TextCodec1()
{
    _logHashSize = TextCodec::LOG_HASHES_SIZE;
    _dictSize = 1 << 13;
    _dictCapacity = 0;
    _dictMap = nullptr;
    _dictList = nullptr;
    _hashMask = (1 << _logHashSize) - 1;
    _staticDictSize = TextCodec::STATIC_DICT_WORDS;
    _isCRLF = false;
    _bsVersion = 8;
    _escapes[0] = TextCodec::ESCAPE_TOKEN2;
    _escapes[1] = TextCodec::ESCAPE_TOKEN1;
    _escapes[2] = ESCAPE_3B_TOKEN2;
    _escapes[3] = ESCAPE_3B_TOKEN1;
    _escapes[4] = ESCAPE_2B_TOKEN2;
    _escapes[5] = ESCAPE_2B_TOKEN1;
    _pCtx = nullptr;
}

TextCodec1::TextCodec1(Context& ctx)
{
    // Actual block size
    const int blockSize = ctx.getInt("blockSize", 0);
    const int log = blockSize >= 8 ? max(min(Global::log2(uint32(blockSize / 8)), 26), TextCodec::LOG_HASHES_SIZE) : TextCodec::LOG_HASHES_SIZE;
    string entropyType = ctx.getString("entropy");
    transform(entropyType.begin(), entropyType.end(), entropyType.begin(), safeToUpper);
    _logHashSize = (entropyType == "TPAQX") ? log + 1 : log;
    _dictSize = 1 << 13;
    _dictCapacity = 0;
    _dictMap = nullptr;
    _dictList = nullptr;
    _hashMask = (1 << _logHashSize) - 1;
    _staticDictSize = TextCodec::STATIC_DICT_WORDS;
    _isCRLF = false;
    _bsVersion = ctx.getInt("bsVersion", 8);
    _escapes[0] = TextCodec::ESCAPE_TOKEN2;
    _escapes[1] = TextCodec::ESCAPE_TOKEN1;
    _escapes[2] = ESCAPE_3B_TOKEN2;
    _escapes[3] = ESCAPE_3B_TOKEN1;
    _escapes[4] = ESCAPE_2B_TOKEN2;
    _escapes[5] = ESCAPE_2B_TOKEN1;
    _pCtx = &ctx;
}

void TextCodec1::reset(int count)
{
    // Select an appropriate initial dictionary size
    const int log = count < 1024 ? 13 : max(min(Global::log2(uint32(count / 128)), 18), 13);
    const int nbEscapes = (_bsVersion >= 8) ? 6 : 2;
    _dictSize = max(TextCodec::STATIC_DICT_WORDS + nbEscapes, 1 << log);
    const int mapSize = 1 << _logHashSize;

    if (_dictMap == nullptr)
        _dictMap = new uint32[mapSize];

    memset(&_dictMap[0], 0, size_t(mapSize) * sizeof(uint32));

    if ((_dictList == nullptr) || (_dictCapacity < _dictSize)) {
        DictEntry* newDict = new DictEntry[_dictSize];
        delete[] _dictList;
        _dictList = newDict;
        _dictCapacity = _dictSize;
    }

    // Always restore static dictionary entries (inverse() overwrites <=8-byte entries with inline _word)
#if __cplusplus >= 201103L
    memcpy(&_dictList[0], &TextCodec::STATIC_DICTIONARY[0], sizeof(TextCodec::STATIC_DICTIONARY));
#else
    for (int i = 0; i < TextCodec::STATIC_DICT_WORDS; i++)
        _dictList[i] = TextCodec::STATIC_DICTIONARY[i];
#endif

    // Add special entries at end of static dictionary
    _staticDictSize = TextCodec::STATIC_DICT_WORDS;

    for (int i = 0; i < nbEscapes; i++) {
        _dictList[_staticDictSize] = DictEntry(&_escapes[i], 0, _staticDictSize, 1);
        _staticDictSize++;
    }

    for (int i = 0; i < _staticDictSize; i++)
        _dictMap[_dictList[i]._hash & _hashMask] = uint32(i + 1);

    // Clear dynamic dictionary pointers so slot reuse only unmaps populated entries.
    for (int i = _staticDictSize; i < _dictSize; i++)
        _dictList[i]._ptr = nullptr;
}

bool TextCodec1::forward(SliceArray<byte>& input, SliceArray<byte>& output, int count)
{
    if ((count > input._length - input._index) ||
        (output._length - output._index < getMaxEncodedLength(count)))
        return false;

    const byte* src = &input._array[input._index];
    byte* dst = &output._array[output._index];
    int srcIdx = 0;
    int dstIdx = 0;

    if (_pCtx != nullptr) {
        Global::DataType dt = (Global::DataType) _pCtx->getInt("dataType", Global::UNDEFINED);

        // Filter out most types. Still check binaries which may contain significant parts of text
        if ((dt != Global::UNDEFINED) && (dt != Global::TEXT) && (dt != Global::BIN))
            return false;
    }

    uint freqs[256] = { 0 };
    byte mode = TextCodec::computeStats(&src[srcIdx], count, freqs, true);

    // Not text ?
    if ((mode & TextCodec::MASK_NOT_TEXT) != byte(0)) {
        if (_pCtx != nullptr)
            _pCtx->putInt("dataType", Global::DataType(mode & TextCodec::MASK_DT));

        return false;
    }

    reset(count);
    const int srcEnd = count;
    const int dstEnd = getMaxEncodedLength(count);
    const int dstEnd4 = dstEnd - 4;
    int emitAnchor = 0; // never less than 0
    int words = _staticDictSize;

    // DOS encoded end of line (CR+LF) ?
    _isCRLF = int(mode & TextCodec::MASK_CRLF) != 0;
    dst[dstIdx++] = mode;
    bool res = true;

    while ((srcIdx < srcEnd) && (src[srcIdx] == TextCodec::SP)) {
        dst[dstIdx++] = TextCodec::SP;
        srcIdx++;
        emitAnchor++;
    }

    int delimAnchor = TextCodec::isText(src[srcIdx]) ? srcIdx - 1 : srcIdx; // previous delimiter
    uint h1 = TextCodec::HASH1;
    uint h2 = TextCodec::HASH1;

    while (srcIdx < srcEnd) {
        const byte cur = src[srcIdx];
        const int8 cType = TextCodec::getType(cur);

        if (cType == 0) {
            if (srcIdx - delimAnchor == 1) {
#if (__cplusplus >= 201103L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L)
                h1 = uint(TextCodec::HASH1) * uint(TextCodec::HASH1) ^ uint(cur) * uint(TextCodec::HASH2);
                h2 = uint(TextCodec::HASH1) * uint(TextCodec::HASH1) ^ (uint(cur) ^ 0x20U) * uint(TextCodec::HASH2);
#else
                h1 = uint(uint64(TextCodec::HASH1) * uint(TextCodec::HASH1)) ^ uint(cur) * uint(TextCodec::HASH2);
                h2 = uint(uint64(TextCodec::HASH1) * uint(TextCodec::HASH1)) ^ (uint(cur) ^ 0x20U) * uint(TextCodec::HASH2);
#endif
            }
            else {
                h1 = h1 * TextCodec::HASH1 ^ uint(cur) * TextCodec::HASH2;
                h2 = h2 * TextCodec::HASH1 ^ uint(cur) * TextCodec::HASH2;
            }

            srcIdx++;
            continue;
        }

        if ((srcIdx > delimAnchor + 2) && (cType > 0)) { // At least 2 letters
            const int length = srcIdx - delimAnchor - 1;

            if (length <= TextCodec::MAX_WORD_LENGTH) {
                // Check word in dictionary
                prefetchRead(&_dictMap[h1 & _hashMask]);
                DictEntry* pe = nullptr;
                const uint32 mapIndex1 = _dictMap[h1 & _hashMask];
                DictEntry* pe1 = (mapIndex1 == 0) ? nullptr : &_dictList[mapIndex1 - 1];

                if ((pe1 != nullptr) && (pe1->_hash == h1) && ((pe1->_data >> 24) == length))
                    pe = pe1;
                else {
                    prefetchRead(&_dictMap[h2 & _hashMask]);
                    const uint32 mapIndex2 = _dictMap[h2 & _hashMask];
                    DictEntry* pe2 = (mapIndex2 == 0) ? nullptr : &_dictList[mapIndex2 - 1];

                    if ((pe2 != nullptr) && (pe2->_hash == h2) && ((pe2->_data >> 24) == length))
                        pe = pe2;
                }

                // Check for hash collisions
                if ((pe != nullptr) && (KANZI_UNLIKELY(!TextCodec::sameWords(&pe->_ptr[1], &src[delimAnchor + 2], length - 1))))
                    pe = nullptr;

                if (pe == nullptr) {
                    // Word not found in the dictionary or hash collision.
                    // Replace entry if not in static dictionary
                    if (((length > 3) || ((length == 3) && (words < TextCodec::THRESHOLD2))) && (pe1 == nullptr)) {
                        DictEntry* pe3 = &_dictList[words];

                        // Unmap the previous entry only if this slot was already populated.
                        if (pe3->_ptr != nullptr)
                            _dictMap[pe3->_hash & _hashMask] = 0;

                        pe3->_ptr = &src[delimAnchor + 1];
                        pe3->_hash = h1;
                        pe3->_data = (length << 24) | words;

                        // Update hash map
                        _dictMap[h1 & _hashMask] = uint32(words + 1);
                        words++;

                        // Dictionary full ? Expand or reset index to end of static dictionary
                        if (words >= _dictSize) {
                            if (expandDictionary() == false)
                                words = _staticDictSize;
                        }
                    }
                }
                else {
                    // Word found in the dictionary
                    // Skip space if only delimiter between 2 word references
                    if ((emitAnchor != delimAnchor) || (src[delimAnchor] != byte(' '))) {
                        const int dIdx = emitSymbols(&src[emitAnchor], &dst[dstIdx], delimAnchor + 1 - emitAnchor, dstEnd - dstIdx);

                        if (dIdx < 0) {
                            res = false;
                            break;
                        }

                        dstIdx += dIdx;
                    }

                    if (dstIdx >= dstEnd4) {
                        res = false;
                        break;
                    }

                    dstIdx += emitWordIndex(&dst[dstIdx], pe->_data & TextCodec::MASK_LENGTH, (pe == pe1) ? 1 : 0);
                    emitAnchor = delimAnchor + 1 + int(pe->_data >> 24);
                }
            }
        }

        // Reset delimiter position
        delimAnchor = srcIdx;
        srcIdx++;
    }

    if (res == true) {
        // Emit last symbols
        const int dIdx = emitSymbols(&src[emitAnchor], &dst[dstIdx], srcEnd - emitAnchor, dstEnd - dstIdx);

        if (dIdx < 0)
            res = false;
        else
            dstIdx += dIdx;

        res &= (srcIdx == srcEnd);
    }

    // Require at least 6.25% reduction so marginal transforms do not hurt downstream stages.
    res &= (dstIdx < count - (count >> 4));

    if (res == true) {
        if (_pCtx != nullptr)
            _pCtx->putInt("dataType", Global::TEXT);

        output._index += dstIdx;
        input._index += srcIdx;
    }

    return res;
}

bool TextCodec1::expandDictionary()
{
    if (_dictSize >= TextCodec::MAX_DICT_SIZE)
        return false;

    const int newDictSize = _dictSize << 1;

    if (_dictCapacity < newDictSize) {
        DictEntry* newDict = new DictEntry[newDictSize];
        memcpy(static_cast<void*>(&newDict[0]), &_dictList[0], sizeof(DictEntry) * _dictSize);
        delete[] _dictList;
        _dictList = newDict;
        _dictCapacity = newDictSize;
    }

    for (int i = _dictSize; i < newDictSize; i++)
        _dictList[i]._ptr = nullptr;

    // Rebuild map in the same order after dictionary growth.
    for (int i = 0; i < _dictSize; i++) {
        _dictMap[_dictList[i]._hash & _hashMask] = uint32(i + 1);
    }

    _dictSize = newDictSize;
    return true;
}

int TextCodec1::emitSymbols(const byte src[], byte dst[], const int srcEnd, const int dstEnd) const
{
    int dstIdx = 0;

    for (int i = 0; i < srcEnd; i++) {
        if (dstIdx >= dstEnd)
            return -1;

// Work around incorrect warning by GCC 7.x.x with C++17
#ifdef __GNUC__
    #if (__GNUC__ == 7) && (__cplusplus > 201402L)
        #pragma GCC diagnostic push
        #pragma GCC diagnostic ignored "-Wswitch"
    #endif
#endif

        const byte cur = src[i];

        switch (cur) {
        case TextCodec::ESCAPE_TOKEN1:
        case TextCodec::ESCAPE_TOKEN2: {
            if (dstIdx + 3 >= dstEnd)
                return -1;

            // Emit special word
            const int idx = (cur == TextCodec::ESCAPE_TOKEN1) ? TextCodec::STATIC_DICT_WORDS + 1 : TextCodec::STATIC_DICT_WORDS;
            dstIdx += emitWordIndex(&dst[dstIdx], idx, 1);
            break;
        }

        case ESCAPE_3B_TOKEN2:
        case ESCAPE_3B_TOKEN1:
        case ESCAPE_2B_TOKEN2:
        case ESCAPE_2B_TOKEN1: {
            if (_bsVersion >= 8) {
                if (dstIdx + 3 >= dstEnd)
                    return -1;

                const int idx = TextCodec::STATIC_DICT_WORDS + 2 + int(cur) - int(ESCAPE_3B_TOKEN2);
                dstIdx += emitWordIndex(&dst[dstIdx], idx, 1);
            }
            else {
                dst[dstIdx++] = cur;
            }

            break;
        }

        case TextCodec::CR:
            if (_isCRLF == false)
                dst[dstIdx++] = cur;

            break;

        default:
            dst[dstIdx++] = cur;
        }
    }

// Work around incorrect warning by GCC 7.x.x with C++17
#ifdef __GNUC__
    #if (__GNUC__ == 7) && (__cplusplus > 201402L)
        #pragma GCC diagnostic pop
    #endif
#endif

    return dstIdx;
}

int TextCodec1::emitWordIndex(byte dst[], int val, int mask) const
{
    if (_bsVersion >= 8) {
        // Use separate escape pairs per index byte length and set bit 7 only on
        // the trailing byte of multi-byte indices so trailing index bytes do not
        // collide with ASCII text while keeping high-bit density below TPAQX's
        // 25% binary-mode threshold.
        if (val < TextCodec::THRESHOLD1) {
            dst[0] = byte(int(TextCodec::ESCAPE_TOKEN2) | mask);
            dst[1] = byte(val);
            return 2;
        }

        if (val < TextCodec::THRESHOLD2) {
            dst[0] = byte(int(ESCAPE_2B_TOKEN2) | mask);
            dst[1] = byte(val >> 7);
            dst[2] = byte(0x80 | (val & 0x7F));
            return 3;
        }

        dst[0] = byte(int(ESCAPE_3B_TOKEN2) | mask);
        dst[1] = byte(val >> 14);
        dst[2] = byte((val >> 7) & 0x7F);
        dst[3] = byte(0x80 | (val & 0x7F));
        return 4;
    }

    dst[0] = byte(int(TextCodec::ESCAPE_TOKEN2) | mask);

    // Emit word index (varint 5 bits + 7 bits + 7 bits)
    if (val >= TextCodec::THRESHOLD1) {
        if (val >= TextCodec::THRESHOLD2) {
            dst[1] = byte(0xE0 | (val >> 14));
            dst[2] = byte(0x80 | (val >> 7));
            dst[3] = byte(0x7F & val);
            return 4;
        }

        dst[1] = byte(0x80 | (val >> 7));
        dst[2] = byte(0x7F & val);
        return 3;
    }

    dst[1] = byte(val);
    return 2;
}

bool TextCodec1::inverse(SliceArray<byte>& input, SliceArray<byte>& output, int count)
{
    if ((count < 2) || (count > input._length - input._index))
       return false;

    const int dstEnd = output._length - output._index;
    reset(dstEnd);

    // Pack static words with length <= 8 inline into DictEntry::_word
    for (int i = 0; i < _staticDictSize; i++) {
        const int len = (_dictList[i]._data >> 24) & 0xFF;

        if (len == 1)
            _dictList[i]._word = uint64(_dictList[i]._ptr[0]);
        else if (len <= 8)
            _dictList[i]._word = uint64(LittleEndian::readLong64(_dictList[i]._ptr));
    }
    const byte* src = &input._array[input._index];
    byte* dst = &output._array[output._index];
    _isCRLF = int(src[0] & TextCodec::MASK_CRLF) != 0;
    const bool isCRLF = _isCRLF;
    int srcIdx = 1;
    int dstIdx = 0;
    const int srcEnd = count;
    int delimAnchor = TextCodec::isText(src[srcIdx]) ? srcIdx - 1 : srcIdx; // previous delimiter
    int words = _staticDictSize;
    int maxWords = _staticDictSize;
    bool wordRun = false;
    bool res = true;

    while ((srcIdx < srcEnd) && (dstIdx < dstEnd)) {
        const byte cur = src[srcIdx];
        const int8 cType = TextCodec::getType(cur);

        if (cType == 0) {
            // Copy contiguous literal runs in a tight inner loop.
            dst[dstIdx++] = cur;
            srcIdx++;

            while ((srcIdx < srcEnd) && (dstIdx < dstEnd) && (TextCodec::getType(src[srcIdx]) == 0))
                dst[dstIdx++] = src[srcIdx++];

            continue;
        }

        if ((srcIdx > delimAnchor + 3) && (cType > 0)) {
            const int length = srcIdx - delimAnchor - 1; // length > 2

            // Only hash and probe when the word is eligible for insertion into an empty slot.
            if ((length <= TextCodec::MAX_WORD_LENGTH) && ((length > 3) || (words < TextCodec::THRESHOLD2))) {
                uint h1 = TextCodec::HASH1;
                h1 = h1 * TextCodec::HASH1 ^ uint(src[delimAnchor + 1]) * TextCodec::HASH2;
                h1 = h1 * TextCodec::HASH1 ^ uint(src[delimAnchor + 2]) * TextCodec::HASH2;

                for (int i = delimAnchor + 3; i < srcIdx; i++)
                    h1 = h1 * TextCodec::HASH1 ^ uint(src[i]) * TextCodec::HASH2;

                if (_dictMap[h1 & _hashMask] == 0) {
                    DictEntry& e = _dictList[words];

                    // Unmap the previous entry; v7 and earlier also cleared bucket 0 on first use.
                    if (words < maxWords)
                        _dictMap[e._hash & _hashMask] = 0;
                    else if (_bsVersion < 8)
                        _dictMap[0] = 0;

                    if (length <= 8) {
                        if (KANZI_LIKELY(delimAnchor + 9 <= srcEnd)) {
                            e._word = uint64(LittleEndian::readLong64(&src[delimAnchor + 1]));
                        }
                        else {
                            kanzi::byte tmp[8] = { kanzi::byte(0) };
                            memcpy(tmp, &src[delimAnchor + 1], size_t(length));
                            e._word = uint64(LittleEndian::readLong64(tmp));
                        }
                    }
                    else {
                        e._ptr = &src[delimAnchor + 1];
                    }

                    e._hash = h1;
                    e._data = (length << 24) | words;

                    _dictMap[h1 & _hashMask] = uint32(words + 1);
                    words++;
                    maxWords = max(maxWords, words);

                    // Dictionary full ? Expand or reset index to end of static dictionary
                    if (words >= _dictSize) {
                        if (expandDictionary() == false)
                            words = _staticDictSize;
                    }
                }
            }
        }

        srcIdx++;

        if ((cur == TextCodec::ESCAPE_TOKEN1) || (cur == TextCodec::ESCAPE_TOKEN2) ||
            ((_bsVersion >= 8) && (cur >= ESCAPE_3B_TOKEN2) && (cur <= ESCAPE_2B_TOKEN1))) {
            // Word in dictionary
            if (srcIdx >= srcEnd) {
                res = false;
                break;
            }

            int idx = int(src[srcIdx++]);

            if (_bsVersion >= 8) {
                if (cur <= TextCodec::ESCAPE_TOKEN1) {
                    if (KANZI_UNLIKELY(idx >= 128)) {
                        res = false;
                        break;
                    }
                }
                else if (cur >= ESCAPE_2B_TOKEN2) {
                    if (srcIdx >= srcEnd) {
                        res = false;
                        break;
                    }

                    const int idx2 = int(src[srcIdx++]);

                    if (KANZI_UNLIKELY(((idx & 0x80) != 0) || ((idx2 & 0x80) == 0))) {
                        res = false;
                        break;
                    }

                    idx = (idx << 7) | (idx2 & 0x7F);

                    if (KANZI_UNLIKELY((idx < TextCodec::THRESHOLD1) || (idx >= maxWords))) {
                        res = false;
                        break;
                    }
                }
                else {
                    if (srcEnd - srcIdx < 2) {
                        res = false;
                        break;
                    }

                    const int idx2 = int(src[srcIdx++]);
                    const int idx3 = int(src[srcIdx++]);

                    if (KANZI_UNLIKELY(((idx & 0xE0) != 0) || ((idx2 & 0x80) != 0) || ((idx3 & 0x80) == 0))) {
                        res = false;
                        break;
                    }

                    idx = (idx << 14) | (idx2 << 7) | (idx3 & 0x7F);

                    if (KANZI_UNLIKELY((idx < TextCodec::THRESHOLD2) || (idx >= maxWords))) {
                        res = false;
                        break;
                    }
                }
            }
            else if (idx >= 128) {
                if (srcIdx >= srcEnd) {
                    res = false;
                    break;
                }

                const int idx2 = int(src[srcIdx++]);

                if (idx2 >= 128) {
                    if (srcIdx >= srcEnd) {
                        res = false;
                        break;
                    }

                    idx = ((idx & 0x1F) << 14) | ((idx2 & 0x7F) << 7) | int(src[srcIdx]);
                    srcIdx++;
                }
                else {
                    idx = ((idx & 0x7F) << 7) | idx2;
                }

                if (KANZI_UNLIKELY(idx >= maxWords)) {
                    res = false;
                    break;
                }
            }

            const DictEntry& entry = _dictList[idx];
            const int length = (entry._data >> 24) & 0xFF;
            const kanzi::byte flipMask = kanzi::byte(((int(cur) & 1) ^ 1) << 5);

            // Emit word
            if (KANZI_LIKELY(length > 1)) {
                // Add space if only delimiter between 2 words (not an escaped delimiter)
                if (wordRun == true)
                    dst[dstIdx++] = TextCodec::SP;

                // Regular word entry
                wordRun = true;
                delimAnchor = srcIdx;

                if (KANZI_LIKELY((length <= 8) && (dstIdx + 8 <= dstEnd))) {
                    // Emit inline characters directly from entry._word with in-register case flip
                    LittleEndian::writeLong64(&dst[dstIdx], int64(entry._word ^ uint64(flipMask)));
                }
                else if (length <= 8) {
                    if (KANZI_UNLIKELY(dstIdx + length > dstEnd)) {
                        res = false;
                        break;
                    }

                    kanzi::byte tmp[8];
                    LittleEndian::writeLong64(tmp, int64(entry._word ^ uint64(flipMask)));
                    memcpy(&dst[dstIdx], tmp, size_t(length));
                }
                else if (KANZI_LIKELY((dstIdx + 16 <= dstEnd) && (srcIdx + 16 <= srcEnd) && (length <= 16))) {
                    // Fast inline 16-byte copy: safe because static words have 16-byte
                    // trailing guard padding and dynamic words lie strictly before src + srcIdx.
                    const kanzi::byte* wptr = entry._ptr;
                    const uint64 w0 = uint64(LittleEndian::readLong64(wptr)) ^ uint64(flipMask);
                    LittleEndian::writeLong64(&dst[dstIdx], int64(w0));
                    memcpy(&dst[dstIdx + 8], wptr + 8, 8);
                }
                else {
                    if (KANZI_UNLIKELY(dstIdx + length > dstEnd)) {
                        res = false;
                        break;
                    }

                    memcpy(&dst[dstIdx], entry._ptr, length);
                    dst[dstIdx] ^= flipMask;
                }

                dstIdx += length;
            }
            else {
                if (KANZI_UNLIKELY((length == 0) || (dstIdx >= dstEnd))) {
                    res = false;
                    break;
                }

                // Escape entry (1 byte)
                wordRun = false;
                delimAnchor = srcIdx - 1;
                dst[dstIdx++] = kanzi::byte(entry._word) ^ flipMask;
            }
        }
        else {
            wordRun = false;
            delimAnchor = srcIdx - 1;

            if ((isCRLF == true) && (cur == TextCodec::LF)) {
                dst[dstIdx++] = TextCodec::CR;

                if (dstIdx >= dstEnd) {
                    res = false;
                    break;
                }
            }

            dst[dstIdx++] = cur;
        }
    }

    res &= (srcIdx == srcEnd);

    if (res == true) {
        output._index += dstIdx;
        input._index += srcIdx;
    }

    return res;
}

TextCodec2::TextCodec2()
{
    _logHashSize = TextCodec::LOG_HASHES_SIZE;
    _dictSize = 1 << 13;
    _dictCapacity = 0;
    _dictMap = nullptr;
    _dictList = nullptr;
    _hashMask = (1 << _logHashSize) - 1;
    _staticDictSize = TextCodec::STATIC_DICT_WORDS;
    _isCRLF = false;
    _pCtx = nullptr;
    _bsVersion = 8;
}

TextCodec2::TextCodec2(Context& ctx)
{
    const int blockSize = ctx.getInt("blockSize", 0);
    const int log = blockSize >= 32 ? max(min(Global::log2(uint32(blockSize / 32)), 24), TextCodec::LOG_HASHES_SIZE) : TextCodec::LOG_HASHES_SIZE;
    string entropyType = ctx.getString("entropy");
    transform(entropyType.begin(), entropyType.end(), entropyType.begin(), safeToUpper);
    _logHashSize = (entropyType == "TPAQX") ? log + 1 : log;
    _dictSize = 1 << 13;
    _dictCapacity = 0;
    _dictMap = nullptr;
    _dictList = nullptr;
    _hashMask = (1 << _logHashSize) - 1;
    _staticDictSize = TextCodec::STATIC_DICT_WORDS;
    _isCRLF = false;
    _pCtx = &ctx;
    _bsVersion = ctx.getInt("bsVersion", 8);
}

void TextCodec2::reset(int count)
{
    // Select an appropriate initial dictionary size
    const int log = count < 1024 ? 13 : max(min(Global::log2(uint32(count / 128)), 18), 13);
    _dictSize = max(TextCodec::STATIC_DICT_WORDS, 1 << log);
    const int mapSize = 1 << _logHashSize;

    if (_dictMap == nullptr)
        _dictMap = new uint32[mapSize];

    memset(&_dictMap[0], 0, size_t(mapSize) * sizeof(uint32));

    if ((_dictList == nullptr) || (_dictCapacity < _dictSize)) {
        DictEntry* newDict = new DictEntry[_dictSize];
        delete[] _dictList;
        _dictList = newDict;
        _dictCapacity = _dictSize;
    }

    // Always restore static dictionary entries (inverse() overwrites <=8-byte entries with inline _word)
#if __cplusplus >= 201103L
    memcpy(&_dictList[0], &TextCodec::STATIC_DICTIONARY[0], sizeof(TextCodec::STATIC_DICTIONARY));
#else
    for (int i = 0; i < TextCodec::STATIC_DICT_WORDS; i++)
        _dictList[i] = TextCodec::STATIC_DICTIONARY[i];
#endif

    for (int i = 0; i < _staticDictSize; i++)
        _dictMap[_dictList[i]._hash & _hashMask] = uint32(i + 1);

    // Clear dynamic dictionary pointers so slot reuse only unmaps populated entries.
    for (int i = _staticDictSize; i < _dictSize; i++)
        _dictList[i]._ptr = nullptr;
}

bool TextCodec2::forward(SliceArray<byte>& input, SliceArray<byte>& output, int count)
{
    if ((count > input._length - input._index) ||
        (output._length - output._index < getMaxEncodedLength(count)))
        return false;

    const byte* src = &input._array[input._index];
    byte* dst = &output._array[output._index];

    if (_pCtx != nullptr) {
        Global::DataType dt = (Global::DataType) _pCtx->getInt("dataType", Global::UNDEFINED);

        // Filter out most types. Still check binaries which may contain significant parts of text
        if ((dt != Global::UNDEFINED) && (dt != Global::TEXT) && (dt != Global::BIN))
            return false;
    }

    uint freqs[256] = { 0 };
    byte mode = TextCodec::computeStats(&src[0], count, freqs, false);

    // Not text ?
    if ((mode & TextCodec::MASK_NOT_TEXT) != byte(0)) {
        if (_pCtx != nullptr)
            _pCtx->putInt("dataType", Global::DataType(mode & TextCodec::MASK_DT));

        return false;
    }

    reset(count);
    const int srcEnd = count;
    const int dstEnd = getMaxEncodedLength(count);
    const int dstEnd3 = dstEnd - 3;
    const int threshold3 = (_bsVersion >= 8) ? V8_INDEX_THRESHOLD3 : V7_INDEX_THRESHOLD3;
    bool elideLitSpace = (_bsVersion >= 8);

    if (elideLitSpace && (_pCtx != nullptr)) {
        string tr = _pCtx->getString("transform");
        transform(tr.begin(), tr.end(), tr.begin(), safeToUpper);

        if (tr.find("BWT") != string::npos)
            elideLitSpace = false;
    }

    int emitAnchor = 0;
    int words = _staticDictSize;
    bool prevWasWord = false;

    // DOS encoded end of line (CR+LF) ?
    _isCRLF = (mode & TextCodec::MASK_CRLF) != byte(0);
    dst[0] = elideLitSpace ? (mode | TextCodec::MASK_ELIDE_LIT_SPACE) : mode;
    bool res = true;
    int srcIdx = 0;
    int dstIdx = 1;

    while ((srcIdx < srcEnd) && (src[srcIdx] == TextCodec::SP)) {
        dst[dstIdx++] = TextCodec::SP;
        srcIdx++;
        emitAnchor++;
    }

    int delimAnchor = TextCodec::isText(src[srcIdx]) ? srcIdx - 1 : srcIdx; // previous delimiter
    uint h1 = TextCodec::HASH1;
    uint h2 = TextCodec::HASH1;

    while (srcIdx < srcEnd) {
        const byte cur = src[srcIdx];
        const int8 cType = TextCodec::getType(cur);

        if (cType == 0) {
            if (srcIdx - delimAnchor == 1) {
#if (__cplusplus >= 201103L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L)
                h1 = uint(TextCodec::HASH1) * uint(TextCodec::HASH1) ^ uint(cur) * uint(TextCodec::HASH2);
                h2 = uint(TextCodec::HASH1) * uint(TextCodec::HASH1) ^ (uint(cur) ^ 0x20U) * uint(TextCodec::HASH2);
#else
                h1 = uint(uint64(TextCodec::HASH1) * uint(TextCodec::HASH1)) ^ uint(cur) * uint(TextCodec::HASH2);
                h2 = uint(uint64(TextCodec::HASH1) * uint(TextCodec::HASH1)) ^ (uint(cur) ^ 0x20U) * uint(TextCodec::HASH2);
#endif
            }
            else {
                h1 = h1 * TextCodec::HASH1 ^ uint(cur) * TextCodec::HASH2;
                h2 = h2 * TextCodec::HASH1 ^ uint(cur) * TextCodec::HASH2;
            }

            srcIdx++;
            continue;
        }

        if ((srcIdx > delimAnchor + 2) && (cType > 0)) {
            const int length = srcIdx - delimAnchor - 1;

            if (length <= TextCodec::MAX_WORD_LENGTH) {
                // Check word in dictionary
                prefetchRead(&_dictMap[h1 & _hashMask]);
                DictEntry* pe = nullptr;
                const uint32 mapIndex1 = _dictMap[h1 & _hashMask];
                DictEntry* pe1 = (mapIndex1 == 0) ? nullptr : &_dictList[mapIndex1 - 1];

                if ((pe1 != nullptr) && (pe1->_hash == h1) && ((pe1->_data >> 24) == length))
                    pe = pe1;
                else {
                    prefetchRead(&_dictMap[h2 & _hashMask]);
                    const uint32 mapIndex2 = _dictMap[h2 & _hashMask];
                    DictEntry* pe2 = (mapIndex2 == 0) ? nullptr : &_dictList[mapIndex2 - 1];

                    if ((pe2 != nullptr) && (pe2->_hash == h2) && ((pe2->_data >> 24) == length))
                        pe = pe2;
                }

                // Check for hash collisions
                if ((pe != nullptr) && (KANZI_UNLIKELY(!TextCodec::sameWords(&pe->_ptr[1], &src[delimAnchor + 2], length - 1))))
                    pe = nullptr;

                if (pe == nullptr) {
                    // Word not found in the dictionary or hash collision.
                    // Replace entry if not in static dictionary
                    if (((length > 3) || ((length == 3) && (words < TextCodec::THRESHOLD2))) && (pe1 == nullptr)) {
                        DictEntry* pe3 = &_dictList[words];

                        // Unmap the previous entry only if this slot was already populated.
                        if (pe3->_ptr != nullptr)
                            _dictMap[pe3->_hash & _hashMask] = 0;

                        pe3->_ptr = &src[delimAnchor + 1];
                        pe3->_hash = h1;
                        pe3->_data = (length << 24) | words;

                        // Update hash map
                        _dictMap[h1 & _hashMask] = uint32(words + 1);
                        words++;

                        // Dictionary full ? Expand or reset index to end of static dictionary
                        if (words >= _dictSize) {
                            if (expandDictionary() == false)
                                words = _staticDictSize;
                        }
                    }
                }
                else {
                    // Word found in the dictionary
                    // Skip space for dict+SP+dict, and (when elideLitSpace) dict+SP+lit and lit+SP+dict
                    int emitStart = emitAnchor;
                    int emitEnd = delimAnchor + 1;

                    if (elideLitSpace) {
                        if ((prevWasWord == true) && (emitStart < delimAnchor) && (src[emitStart] == TextCodec::SP) && (TextCodec::getType(src[emitStart + 1]) == 0))
                            emitStart++;

                        if ((emitStart < delimAnchor) && (src[delimAnchor] == TextCodec::SP) && (TextCodec::getType(src[delimAnchor - 1]) == 0))
                            emitEnd = delimAnchor;
                    }

                    if ((emitStart == delimAnchor) && (src[delimAnchor] == TextCodec::SP))
                        emitEnd = delimAnchor;

                    if (emitStart < emitEnd) {
                        const int dIdx = emitSymbols(&src[emitStart], &dst[dstIdx], emitEnd - emitStart, dstEnd - dstIdx);

                        if (dIdx < 0) {
                            res = false;
                            break;
                        }

                        dstIdx += dIdx;
                    }

                    if (dstIdx >= dstEnd3) {
                        res = false;
                        break;
                    }

                    // Case flip is encoded as 0x80
                    dst[dstIdx] = TextCodec::MASK_FLIP_CASE;
                    dstIdx += (pe == pe1 ? 0 : 1);
                    dstIdx += emitWordIndex(&dst[dstIdx], pe->_data & TextCodec::MASK_LENGTH, threshold3);
                    emitAnchor = delimAnchor + 1 + (pe->_data >> 24);
                    prevWasWord = true;
                }
            }
        }

        // Reset delimiter position
        delimAnchor = srcIdx;
        srcIdx++;
    }

    if (res == true) {
        // Emit last symbols
        int emitStart = emitAnchor;

        if (elideLitSpace && (prevWasWord == true) && (emitStart + 1 < srcEnd) && (src[emitStart] == TextCodec::SP) && (TextCodec::getType(src[emitStart + 1]) == 0))
            emitStart++;

        const int dIdx = emitSymbols(&src[emitStart], &dst[dstIdx], srcEnd - emitStart, dstEnd - dstIdx);

        if (dIdx < 0)
            res = false;
        else
            dstIdx += dIdx;

        res &= (srcIdx == srcEnd);
    }

    // Require at least 6.25% reduction so marginal transforms do not hurt downstream stages.
    res &= (dstIdx < count - (count >> 4));

    if (res == true) {
        if (_pCtx != nullptr)
            _pCtx->putInt("dataType", Global::TEXT);

        output._index += dstIdx;
        input._index += srcIdx;
    }

    return res;
}

bool TextCodec2::expandDictionary()
{
    if (_dictSize >= TextCodec::MAX_DICT_SIZE)
        return false;

    const int newDictSize = _dictSize << 1;

    if (_dictCapacity < newDictSize) {
        DictEntry* newDict = new DictEntry[newDictSize];
        memcpy(static_cast<void*>(&newDict[0]), &_dictList[0], sizeof(DictEntry) * _dictSize);
        delete[] _dictList;
        _dictList = newDict;
        _dictCapacity = newDictSize;
    }

    for (int i = _dictSize; i < newDictSize; i++)
        _dictList[i]._ptr = nullptr;

    // Rebuild map in the same order after dictionary growth.
    for (int i = 0; i < _dictSize; i++) {
        _dictMap[_dictList[i]._hash & _hashMask] = uint32(i + 1);
    }

    _dictSize = newDictSize;
    return true;
}

int TextCodec2::emitSymbols(const byte src[], byte dst[], const int srcEnd, const int dstEnd) const
{
    // Work around incorrect warning by GCC 7.x.x with C++17
    #ifdef __GNUC__
        #if (__GNUC__ == 7) && (__cplusplus > 201402L)
            #pragma GCC diagnostic push
            #pragma GCC diagnostic ignored "-Wswitch"
        #endif
    #endif

    int dstIdx = 0;

    if (srcEnd < (dstEnd >> 1)) {
        for (int i = 0; i < srcEnd; i++) {
            switch (src[i]) {
            case TextCodec::ESCAPE_TOKEN1:
                dst[dstIdx++] = TextCodec::ESCAPE_TOKEN1;
                dst[dstIdx++] = TextCodec::ESCAPE_TOKEN1;
                break;

            case TextCodec::CR:
                if (_isCRLF == false)
                    dst[dstIdx++] = src[i];

                break;

            default:
                dst[dstIdx] = TextCodec::ESCAPE_TOKEN1;
                dstIdx += int(src[i] >> 7);
                dst[dstIdx++] = src[i];
            }
        }
    }
    else {
        for (int i = 0; i < srcEnd; i++) {
            switch (src[i]) {
            case TextCodec::ESCAPE_TOKEN1:
                if (dstIdx >= dstEnd - 1)
                    return -1;

                dst[dstIdx++] = TextCodec::ESCAPE_TOKEN1;
                dst[dstIdx++] = TextCodec::ESCAPE_TOKEN1;
                break;

            case TextCodec::CR:
                if (_isCRLF == false) {
                    if (dstIdx >= dstEnd)
                        return -1;

                    dst[dstIdx++] = src[i];
                }

                break;

            default:
                if (src[i] >= kanzi::byte(128)) {
                    if (dstIdx >= dstEnd)
                        return -1;

                    dst[dstIdx++] = TextCodec::ESCAPE_TOKEN1;
                }

                if (dstIdx >= dstEnd)
                    return -1;

                dst[dstIdx++] = src[i];
            }
        }
    }

    // Work around incorrect warning by GCC 7.x.x with C++17
    #ifdef __GNUC__
        #if (__GNUC__ == 7) && (__cplusplus > 201402L)
            #pragma GCC diagnostic pop
        #endif
    #endif

    return dstIdx;
}

int TextCodec2::emitWordIndex(kanzi::byte dst[], int wIdx, int threshold3)
{
    // 0x80 is reserved to first symbol case flip
    if (wIdx < V7_INDEX_THRESHOLD2) {
        dst[0] = kanzi::byte(0x81 + wIdx);
        return 1;
    }

    if (wIdx < threshold3) {
        // Encode the rank relative to the one-byte range.
        wIdx -= V7_INDEX_THRESHOLD2;
        dst[0] = kanzi::byte(0xC0 | (wIdx >> 8));
        dst[1] = kanzi::byte(wIdx);
        return 2;
    }

    // Encode the rank relative to the one- and two-byte ranges.
    wIdx -= threshold3;
    const int prefix3 = (threshold3 == V8_INDEX_THRESHOLD3) ? 0xF8 : 0xF0;
    dst[0] = kanzi::byte(prefix3 | (wIdx >> 16));
    dst[1] = kanzi::byte(wIdx >> 8);
    dst[2] = kanzi::byte(wIdx);
    return 3;
}

bool TextCodec2::inverse(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    if ((count < 2) || (count > input._length - input._index))
        return false;

    const int dstEnd = output._length - output._index;
    reset(dstEnd);

    // Pack static words with length <= 8 inline into DictEntry::_word
    for (int i = 0; i < _staticDictSize; i++) {
        if (((_dictList[i]._data >> 24) & 0xFF) <= 8)
            _dictList[i]._word = uint64(LittleEndian::readLong64(_dictList[i]._ptr));
    }
    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[output._index];
    _isCRLF = (src[0] & TextCodec::MASK_CRLF) != kanzi::byte(0);
    const bool isCRLF = _isCRLF;
    const bool elideLitSpace = (_bsVersion >= 8) && ((src[0] & TextCodec::MASK_ELIDE_LIT_SPACE) != kanzi::byte(0));
    int srcIdx = 1;
    int dstIdx = 0;
    const int srcEnd = count;
    int delimAnchor = TextCodec::isText(src[srcIdx]) ? srcIdx - 1 : srcIdx; // previous delimiter
    int words = _staticDictSize;
    int maxWords = _staticDictSize;
    bool wordRun = false;
    bool prevWasLit = false;
    bool res = true;
    const bool oldEncoding = _bsVersion < 6;
    const bool rankedEncoding = _bsVersion >= 7;
    const int twoByteMask = (_bsVersion >= 8) ? 0x3F : 0x1F;
    const int threshold3 = (_bsVersion >= 8) ? V8_INDEX_THRESHOLD3 : V7_INDEX_THRESHOLD3;

    while ((srcIdx < srcEnd) && (dstIdx < dstEnd)) {
        kanzi::byte cur = src[srcIdx];
        const int8 cType = TextCodec::getType(cur);

        if (cType == 0) {
            if (elideLitSpace && (wordRun == true)) {
                dst[dstIdx++] = TextCodec::SP;
                wordRun = false;

                if (KANZI_UNLIKELY(dstIdx >= dstEnd)) {
                    res = false;
                    break;
                }
            }

            if (elideLitSpace) {
                delimAnchor = srcIdx - 1;
                prevWasLit = true;
            }

            // Copy contiguous literal runs in a tight inner loop.
            dst[dstIdx++] = cur;
            srcIdx++;

            while ((srcIdx < srcEnd) && (dstIdx < dstEnd) && (TextCodec::getType(src[srcIdx]) == 0))
                dst[dstIdx++] = src[srcIdx++];

            continue;
        }

        if ((srcIdx > delimAnchor + 3) && ((cType > 0) || (elideLitSpace && prevWasLit && (cur >= TextCodec::MASK_80)))) {
            const int length = srcIdx - delimAnchor - 1; // length > 2

            // Only hash and probe when the word is eligible for insertion into an empty slot.
            if ((length <= TextCodec::MAX_WORD_LENGTH) && ((length > 3) || (words < TextCodec::THRESHOLD2))) {
                uint h1 = TextCodec::HASH1;
                h1 = h1 * TextCodec::HASH1 ^ uint(src[delimAnchor + 1]) * TextCodec::HASH2;
                h1 = h1 * TextCodec::HASH1 ^ uint(src[delimAnchor + 2]) * TextCodec::HASH2;

                for (int i = delimAnchor + 3; i < srcIdx; i++)
                    h1 = h1 * TextCodec::HASH1 ^ uint(src[i]) * TextCodec::HASH2;

                if (_dictMap[h1 & _hashMask] == 0) {
                    DictEntry& e = _dictList[words];

                    // Unmap the previous entry; v7 and earlier also cleared bucket 0 on first use.
                    if (words < maxWords)
                        _dictMap[e._hash & _hashMask] = 0;
                    else if (_bsVersion < 8)
                        _dictMap[0] = 0;

                    if (length <= 8) {
                        if (KANZI_LIKELY(delimAnchor + 9 <= srcEnd)) {
                            e._word = uint64(LittleEndian::readLong64(&src[delimAnchor + 1]));
                        }
                        else {
                            kanzi::byte tmp[8] = { kanzi::byte(0) };
                            memcpy(tmp, &src[delimAnchor + 1], size_t(length));
                            e._word = uint64(LittleEndian::readLong64(tmp));
                        }
                    }
                    else {
                        e._ptr = &src[delimAnchor + 1];
                    }

                    e._hash = h1;
                    e._data = (length << 24) | words;

                    _dictMap[h1 & _hashMask] = uint32(words + 1);
                    words++;
                    maxWords = max(maxWords, words);

                    // Dictionary full ? Expand or reset index to end of static dictionary
                    if (words >= _dictSize) {
                        if (expandDictionary() == false)
                            words = _staticDictSize;
                    }
                }
            }
        }

        srcIdx++;
        kanzi::byte flipMask = kanzi::byte(0);

        if (cur >= TextCodec::MASK_80) {
            if (elideLitSpace && prevWasLit)
                wordRun = true;

            prevWasLit = false;
            // Word in dictionary
            int idx;

            if (oldEncoding == true) {
                // Read word index (varint 5 bits + 7 bits + 7 bits)
                flipMask = cur & TextCodec::MASK_20;
                idx = int(cur & TextCodec::MASK_1F);

                if ((cur & TextCodec::MASK_40) != kanzi::byte(0)) {
                    if (KANZI_UNLIKELY(srcIdx >= srcEnd)) {
                        res = false;
                        break;
                    }

                    const int idx2 = int(src[srcIdx++]);

                    if (idx2 >= 128) {
                        if (KANZI_UNLIKELY(srcIdx >= srcEnd)) {
                            res = false;
                            break;
                        }

                        idx = (idx << 14) | ((idx2 & 0x7F) << 7) | int(src[srcIdx]);
                        srcIdx++;
                    }
                    else {
                        idx = (idx << 7) | idx2;
                    }

                    // Sanity check
                    if (KANZI_UNLIKELY(idx >= maxWords)) {
                        res = false;
                        break;
                    }
                }
            }
            else {
                if (cur == TextCodec::MASK_80) {
                    // Flip first char case
                    flipMask = TextCodec::MASK_20;

                    if (KANZI_UNLIKELY(srcIdx >= srcEnd)) {
                        res = false;
                        break;
                    }

                    cur = src[srcIdx++];
                }

                // Read word index
                // 10xxxxxx => 1 byte (0x81..0xBF)
                // 11xxxxxx => 2 bytes (0xC0..0xDF in v7, 0xC0..0xF7 in v8)
                // 1111xxxx => 3 bytes (0xF0..0xFF in v7, 0xF8..0xFF in v8)
                idx = int(cur) & 0x7F;
                const bool oneByte = idx < 64;

                if (idx >= 64) {
                    const bool threeBytes = (_bsVersion >= 8) ? (idx >= 120) : (idx >= 112);

                    if (threeBytes) {
                        if (KANZI_UNLIKELY(srcEnd - srcIdx < 2)) {
                            res = false;
                            break;
                        }

                        const int threeByteMask = (_bsVersion >= 8) ? 0x07 : 0x0F;
                        idx = ((idx & threeByteMask) << 16) | (int(src[srcIdx]) << 8) | int(src[srcIdx + 1]);
                        srcIdx += 2;
                    }
                    else {
                        if (KANZI_UNLIKELY((_bsVersion < 8) && (idx >= 96))) {
                            res = false;
                            break;
                        }

                        if (KANZI_UNLIKELY(srcIdx >= srcEnd)) {
                            res = false;
                            break;
                        }

                        idx = ((idx & twoByteMask) << 8) | int(src[srcIdx]);
                        srcIdx++;
                    }

                    if (rankedEncoding == true) {
                        // Add the rank of the shorter forms. This prevents
                        // zero or negative dictionary indexes for malformed
                        // multi-byte encodings such as C0 00 or F0 00 00.
                        idx += threeBytes ? threshold3 : V7_INDEX_THRESHOLD2;

                        if (KANZI_UNLIKELY(idx >= maxWords)) {
                            res = false;
                            break;
                        }
                    }
                    else if (KANZI_UNLIKELY(idx > maxWords)) {
                        // V6 uses the original one-based dictionary index.
                        res = false;
                        break;
                    }
                }

                if (KANZI_UNLIKELY(idx == 0)) {
                    res = false;
                    break;
                }

                idx -= rankedEncoding ? int(oneByte) : 1;
            }

            const DictEntry& entry = _dictList[idx];
            const int length = (entry._data >> 24) & 0xFF;

            // Emit word
            if (KANZI_LIKELY(length > 1)) {
                // Add space if only delimiter between 2 words (not an escaped delimiter)
                if (wordRun == true)
                    dst[dstIdx++] = TextCodec::SP;

                // Regular word entry
                wordRun = true;
                delimAnchor = srcIdx;

                if (KANZI_LIKELY((length <= 8) && (dstIdx + 8 <= dstEnd))) {
                    // Emit inline characters directly from entry._word with in-register case flip
                    LittleEndian::writeLong64(&dst[dstIdx], int64(entry._word ^ uint64(flipMask)));
                }
                else if (length <= 8) {
                    if (KANZI_UNLIKELY(dstIdx + length > dstEnd)) {
                        res = false;
                        break;
                    }

                    kanzi::byte tmp[8];
                    LittleEndian::writeLong64(tmp, int64(entry._word ^ uint64(flipMask)));
                    memcpy(&dst[dstIdx], tmp, size_t(length));
                }
                else if (KANZI_LIKELY((dstIdx + 16 <= dstEnd) && (srcIdx + 16 <= srcEnd) && (length <= 16))) {
                    // Fast inline 16-byte copy: safe because static words have 16-byte
                    // trailing guard padding and dynamic words lie strictly before src + srcIdx.
                    const kanzi::byte* wptr = entry._ptr;
                    const uint64 w0 = uint64(LittleEndian::readLong64(wptr)) ^ uint64(flipMask);
                    LittleEndian::writeLong64(&dst[dstIdx], int64(w0));
                    memcpy(&dst[dstIdx + 8], wptr + 8, 8);
                }
                else {
                    if (KANZI_UNLIKELY(dstIdx + length > dstEnd)) {
                        res = false;
                        break;
                    }

                    memcpy(&dst[dstIdx], entry._ptr, length);
                    dst[dstIdx] ^= flipMask;
                }

                dstIdx += length;
            }
            else {
                if (KANZI_UNLIKELY((length == 0) || (dstIdx >= dstEnd))) {
                    res = false;
                    break;
                }

                // Escape entry (1 byte)
                wordRun = false;
                delimAnchor = srcIdx - 1;
                dst[dstIdx++] = kanzi::byte(entry._word) ^ flipMask;
            }
        }
        else {
            if (cur == TextCodec::ESCAPE_TOKEN1) {
                if (KANZI_UNLIKELY(srcIdx >= srcEnd)) {
                    res = false;
                    break;
                }

                dst[dstIdx++] = src[srcIdx++];
            }
            else {
                if ((isCRLF == true) && (cur == TextCodec::LF)) {
                    dst[dstIdx++] = TextCodec::CR;

                    if (KANZI_UNLIKELY(dstIdx >= dstEnd)) {
                        res = false;
                        break;
                    }
                }

                dst[dstIdx++] = cur;
            }

            wordRun = false;
            prevWasLit = false;
            delimAnchor = srcIdx - 1;
        }
    }

    res &= (srcIdx == srcEnd);

    if (res == true) {
        output._index += dstIdx;
        input._index += srcIdx;
    }

    return res;
}
