#include "donner/engine/anim/TestCharacter.h"

namespace donner::engine {

std::string_view TestCharacterRigSvg() {
  static constexpr std::string_view kRigSvg =
      R"SVG(<svg xmlns="http://www.w3.org/2000/svg" xmlns:anim="urn:donner:anim:1" width="128" height="128" viewBox="0 0 128 128">
  <metadata>
    <anim:rig version="1">
      <anim:bone id="root" x="64" y="82" rotation="0" length="10"/>
      <anim:bone id="torso" parent="root" x="0" y="0" rotation="-90" length="26"/>
      <anim:bone id="head" parent="torso" x="26" y="0" rotation="0" length="18"/>
      <anim:bone id="scarf_tail" parent="torso" x="22" y="-6" rotation="-90" length="22"/>
      <anim:bone id="arm_l_upper" parent="torso" x="20" y="-10" rotation="210" length="16"/>
      <anim:bone id="arm_l_lower" parent="arm_l_upper" x="16" y="0" rotation="10" length="14"/>
      <anim:bone id="arm_r_upper" parent="torso" x="20" y="10" rotation="150" length="16"/>
      <anim:bone id="arm_r_lower" parent="arm_r_upper" x="16" y="0" rotation="-10" length="14"/>
      <anim:bone id="leg_l_upper" parent="root" x="-7" y="2" rotation="96" length="18"/>
      <anim:bone id="leg_l_lower" parent="leg_l_upper" x="18" y="0" rotation="-6" length="16"/>
      <anim:bone id="leg_r_upper" parent="root" x="7" y="2" rotation="84" length="18"/>
      <anim:bone id="leg_r_lower" parent="leg_r_upper" x="18" y="0" rotation="6" length="16"/>

      <anim:ik id="throw_ik" upper="arm_r_upper" lower="arm_r_lower" target="96 58" bend="-1" weight="0"/>
      <anim:lookat id="head_look" bone="head" target="108 46" offset="-90" weight="0"/>
      <anim:spring id="scarf_spring" bone="scarf_tail" stiffness="90" damping="9" gravity="120" max-angle="55" weight="1"/>

      <anim:slot name="hat" options="hat_beanie hat_cap hat_crown" default="hat_beanie"/>
      <anim:slot name="shirt" options="shirt_plain shirt_stripe" default="shirt_plain"/>
      <anim:color-var name="primary" value="#3b82f6"/>
      <anim:color-var name="accent" value="#ef4444"/>
      <anim:color-var name="skin" value="#fde68a"/>

      <anim:clip name="idle" duration="1.2" loop="true">
        <anim:track type="transform" target="root">
          <anim:key time="0.0" y="0" interp="bezier" out-bezier="0.42 0"/>
          <anim:key time="0.6" y="-3" interp="bezier" in-bezier="0.58 1" out-bezier="0.42 0"/>
          <anim:key time="1.2" y="0" in-bezier="0.58 1"/>
        </anim:track>
        <anim:track type="transform" target="torso">
          <anim:key time="0.0" rotation="-2" interp="linear"/>
          <anim:key time="0.6" rotation="2" interp="linear"/>
          <anim:key time="1.2" rotation="-2"/>
        </anim:track>
        <anim:track type="transform" target="head">
          <anim:key time="0.0" rotation="3" interp="linear"/>
          <anim:key time="0.6" rotation="-3" interp="linear"/>
          <anim:key time="1.2" rotation="3"/>
        </anim:track>
        <anim:track type="transform" target="arm_l_upper">
          <anim:key time="0.0" rotation="6" interp="linear"/>
          <anim:key time="0.6" rotation="-4" interp="linear"/>
          <anim:key time="1.2" rotation="6"/>
        </anim:track>
        <anim:track type="transform" target="arm_r_upper">
          <anim:key time="0.0" rotation="-6" interp="linear"/>
          <anim:key time="0.6" rotation="4" interp="linear"/>
          <anim:key time="1.2" rotation="-6"/>
        </anim:track>
        <anim:track type="visibility" target="prop_orb">
          <anim:key time="0.0" visible="false"/>
        </anim:track>
      </anim:clip>

      <anim:clip name="walk" duration="0.8" loop="true">
        <anim:track type="transform" target="root">
          <anim:key time="0.0" y="0" interp="linear"/>
          <anim:key time="0.2" y="-5" interp="linear"/>
          <anim:key time="0.4" y="0" interp="linear"/>
          <anim:key time="0.6" y="-5" interp="linear"/>
          <anim:key time="0.8" y="0"/>
        </anim:track>
        <anim:track type="transform" target="torso">
          <anim:key time="0.0" rotation="8" interp="linear"/>
          <anim:key time="0.4" rotation="10" interp="linear"/>
          <anim:key time="0.8" rotation="8"/>
        </anim:track>
        <anim:track type="transform" target="leg_l_upper">
          <anim:key time="0.0" rotation="-32" interp="linear"/>
          <anim:key time="0.4" rotation="32" interp="linear"/>
          <anim:key time="0.8" rotation="-32"/>
        </anim:track>
        <anim:track type="transform" target="leg_l_lower">
          <anim:key time="0.0" rotation="10" interp="linear"/>
          <anim:key time="0.2" rotation="35" interp="linear"/>
          <anim:key time="0.4" rotation="5" interp="linear"/>
          <anim:key time="0.8" rotation="10"/>
        </anim:track>
        <anim:track type="transform" target="leg_r_upper">
          <anim:key time="0.0" rotation="32" interp="linear"/>
          <anim:key time="0.4" rotation="-32" interp="linear"/>
          <anim:key time="0.8" rotation="32"/>
        </anim:track>
        <anim:track type="transform" target="leg_r_lower">
          <anim:key time="0.0" rotation="5" interp="linear"/>
          <anim:key time="0.6" rotation="35" interp="linear"/>
          <anim:key time="0.8" rotation="5"/>
        </anim:track>
        <anim:track type="transform" target="arm_l_upper">
          <anim:key time="0.0" rotation="30" interp="linear"/>
          <anim:key time="0.4" rotation="-30" interp="linear"/>
          <anim:key time="0.8" rotation="30"/>
        </anim:track>
        <anim:track type="transform" target="arm_r_upper">
          <anim:key time="0.0" rotation="-30" interp="linear"/>
          <anim:key time="0.4" rotation="30" interp="linear"/>
          <anim:key time="0.8" rotation="-30"/>
        </anim:track>
        <anim:track type="visibility" target="prop_orb">
          <anim:key time="0.0" visible="false"/>
        </anim:track>
        <anim:event name="footstep_left" time="0.2" x="58" y="116" payload="left"/>
        <anim:event name="footstep_right" time="0.6" x="70" y="116" payload="right"/>
      </anim:clip>

      <anim:clip name="jump" duration="0.7" loop="false">
        <anim:track type="transform" target="root">
          <anim:key time="0.0" y="0" interp="linear"/>
          <anim:key time="0.15" y="10" interp="hermite" out-slope="-140"/>
          <anim:key time="0.38" y="-24" interp="hermite" in-slope="0" out-slope="0"/>
          <anim:key time="0.58" y="6" interp="linear"/>
          <anim:key time="0.7" y="0"/>
        </anim:track>
        <anim:track type="transform" target="torso">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.15" rotation="16" interp="linear"/>
          <anim:key time="0.38" rotation="-8" interp="linear"/>
          <anim:key time="0.58" rotation="12" interp="linear"/>
          <anim:key time="0.7" rotation="0"/>
        </anim:track>
        <anim:track type="transform" target="arm_l_upper">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.15" rotation="35" interp="linear"/>
          <anim:key time="0.38" rotation="-110" interp="linear"/>
          <anim:key time="0.7" rotation="0"/>
        </anim:track>
        <anim:track type="transform" target="arm_r_upper">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.15" rotation="-35" interp="linear"/>
          <anim:key time="0.38" rotation="-120" interp="linear"/>
          <anim:key time="0.7" rotation="0"/>
        </anim:track>
        <anim:track type="transform" target="leg_l_upper">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.15" rotation="-28" interp="linear"/>
          <anim:key time="0.38" rotation="-42" interp="linear"/>
          <anim:key time="0.7" rotation="0"/>
        </anim:track>
        <anim:track type="transform" target="leg_l_lower">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.15" rotation="48" interp="linear"/>
          <anim:key time="0.38" rotation="65" interp="linear"/>
          <anim:key time="0.7" rotation="0"/>
        </anim:track>
        <anim:track type="transform" target="leg_r_upper">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.15" rotation="-24" interp="linear"/>
          <anim:key time="0.38" rotation="-35" interp="linear"/>
          <anim:key time="0.7" rotation="0"/>
        </anim:track>
        <anim:track type="transform" target="leg_r_lower">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.15" rotation="44" interp="linear"/>
          <anim:key time="0.38" rotation="58" interp="linear"/>
          <anim:key time="0.7" rotation="0"/>
        </anim:track>
        <anim:track type="visibility" target="prop_orb">
          <anim:key time="0.0" visible="false"/>
        </anim:track>
        <anim:event name="liftoff" time="0.15" x="64" y="116"/>
        <anim:event name="land" time="0.58" x="64" y="116"/>
      </anim:clip>

      <anim:clip name="throw" duration="0.6" loop="false">
        <anim:track type="transform" target="torso">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.2" rotation="-22" interp="linear"/>
          <anim:key time="0.34" rotation="22" interp="linear"/>
          <anim:key time="0.6" rotation="0"/>
        </anim:track>
        <anim:track type="number" target="throw_ik" property="weight">
          <anim:key time="0.0" value="1" interp="constant"/>
          <anim:key time="0.5" value="0"/>
        </anim:track>
        <anim:track type="transform" target="ik:throw_ik">
          <anim:key time="0.0" x="88" y="68" interp="linear"/>
          <anim:key time="0.2" x="42" y="42" interp="linear"/>
          <anim:key time="0.32" x="102" y="44" interp="linear"/>
          <anim:key time="0.48" x="96" y="74" interp="linear"/>
          <anim:key time="0.6" x="88" y="74"/>
        </anim:track>
        <anim:track type="transform" target="arm_l_upper">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.2" rotation="-55" interp="linear"/>
          <anim:key time="0.34" rotation="40" interp="linear"/>
          <anim:key time="0.6" rotation="0"/>
        </anim:track>
        <anim:track type="visibility" target="prop_orb">
          <anim:key time="0.0" visible="true"/>
          <anim:key time="0.32" visible="false"/>
        </anim:track>
        <anim:event name="release" time="0.32" x="102" y="44" payload="orb"/>
      </anim:clip>

      <anim:clip name="hit" duration="0.5" loop="false">
        <anim:track type="transform" target="root">
          <anim:key time="0.0" x="0" y="0" interp="linear"/>
          <anim:key time="0.12" x="-14" y="-4" interp="linear"/>
          <anim:key time="0.3" x="-10" y="2" interp="linear"/>
          <anim:key time="0.5" x="0" y="0"/>
        </anim:track>
        <anim:track type="transform" target="torso">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.12" rotation="-32" interp="linear"/>
          <anim:key time="0.35" rotation="-14" interp="linear"/>
          <anim:key time="0.5" rotation="0"/>
        </anim:track>
        <anim:track type="transform" target="head">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.12" rotation="-28" interp="linear"/>
          <anim:key time="0.5" rotation="0"/>
        </anim:track>
        <anim:track type="transform" target="arm_l_upper">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.12" rotation="-75" interp="linear"/>
          <anim:key time="0.5" rotation="0"/>
        </anim:track>
        <anim:track type="transform" target="arm_r_upper">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.12" rotation="-85" interp="linear"/>
          <anim:key time="0.5" rotation="0"/>
        </anim:track>
        <anim:track type="opacity" target="character_parts">
          <anim:key time="0.0" value="1.0" interp="linear"/>
          <anim:key time="0.1" value="0.45" interp="linear"/>
          <anim:key time="0.22" value="1.0"/>
        </anim:track>
        <anim:track type="visibility" target="prop_orb">
          <anim:key time="0.0" visible="false"/>
        </anim:track>
        <anim:event name="impact" time="0.05" x="64" y="64"/>
      </anim:clip>

      <anim:clip name="fall" duration="0.8" loop="false">
        <anim:track type="transform" target="root">
          <anim:key time="0.0" x="0" y="0" rotation="0" interp="linear"/>
          <anim:key time="0.25" x="-10" y="-6" rotation="-35" interp="linear"/>
          <anim:key time="0.55" x="-20" y="24" rotation="-88" interp="linear"/>
          <anim:key time="0.8" x="-22" y="24" rotation="-90"/>
        </anim:track>
        <anim:track type="transform" target="arm_l_upper">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.25" rotation="-95" interp="linear"/>
          <anim:key time="0.65" rotation="-40"/>
        </anim:track>
        <anim:track type="transform" target="arm_r_upper">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.25" rotation="-110" interp="linear"/>
          <anim:key time="0.65" rotation="-30"/>
        </anim:track>
        <anim:track type="transform" target="leg_l_upper">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.25" rotation="-35" interp="linear"/>
          <anim:key time="0.65" rotation="-8"/>
        </anim:track>
        <anim:track type="transform" target="leg_r_upper">
          <anim:key time="0.0" rotation="0" interp="linear"/>
          <anim:key time="0.25" rotation="-20" interp="linear"/>
          <anim:key time="0.65" rotation="10"/>
        </anim:track>
        <anim:track type="visibility" target="prop_orb">
          <anim:key time="0.0" visible="false"/>
        </anim:track>
        <anim:event name="ground_hit" time="0.55" x="44" y="108"/>
      </anim:clip>
    </anim:rig>
  </metadata>

  <rect id="bg_ground" x="0" y="114" width="128" height="14" fill="#e2e8f0"/>
  <g id="character_parts">
    <path id="scarf_path" d="M 58 60 C 50 58 46 62 42 64 C 38 66 35 72 34 78 L 40 80 C 42 74 45 70 49 68 C 53 66 57 65 60 66 Z" fill="#ef4444" stroke="#7f1d1d" stroke-width="1.5" anim:skin="torso scarf_tail" anim:fill-var="accent"/>

    <g id="leg_l_upper_art" anim:bone="leg_l_upper">
      <rect x="52" y="82" width="10" height="20" rx="5" fill="#1e293b"/>
    </g>
    <g id="leg_l_lower_art" anim:bone="leg_l_lower">
      <rect x="50" y="99" width="10" height="16" rx="4" fill="#334155"/>
      <rect x="48" y="111" width="15" height="6" rx="3" fill="#0f172a"/>
    </g>

    <g id="arm_l_upper_art" anim:bone="arm_l_upper">
      <rect x="44" y="59" width="10" height="18" rx="5" fill="#2563eb" anim:fill-var="primary"/>
    </g>
    <g id="arm_l_lower_art" anim:bone="arm_l_lower">
      <rect x="38" y="73" width="9" height="15" rx="4" fill="#fde68a" anim:fill-var="skin"/>
    </g>

    <g id="torso_art" anim:bone="torso">
      <g id="shirt_plain">
        <rect id="shirt_plain_body" x="50" y="56" width="28" height="30" rx="8" fill="#3b82f6" stroke="#1e3a8a" stroke-width="1.8" anim:fill-var="primary"/>
      </g>
      <g id="shirt_stripe" display="none">
        <rect id="shirt_stripe_body" x="50" y="56" width="28" height="30" rx="8" fill="#3b82f6" stroke="#1e3a8a" stroke-width="1.8" anim:fill-var="primary"/>
        <rect id="shirt_stripe_band" x="51" y="67" width="26" height="6" fill="#ef4444" anim:fill-var="accent"/>
      </g>
      <rect id="scarf_collar" x="52" y="54" width="24" height="7" rx="3.5" fill="#ef4444" stroke="#7f1d1d" stroke-width="1.4" anim:fill-var="accent"/>
    </g>

    <g id="head_art" anim:bone="head">
      <circle id="head_shape" cx="64" cy="41" r="15" fill="#fde68a" stroke="#92400e" stroke-width="1.8" anim:fill-var="skin"/>
      <circle cx="60" cy="40" r="2.2" fill="#0f172a"/>
      <circle cx="70" cy="40" r="2.2" fill="#0f172a"/>
      <path d="M 60 46 Q 65 50 70 46" fill="none" stroke="#0f172a" stroke-width="1.8" stroke-linecap="round"/>
      <g id="hat_beanie">
        <path id="hat_beanie_dome" d="M 49 36 C 49 23 79 23 79 36 Z" fill="#ef4444" stroke="#7f1d1d" stroke-width="1.5" anim:fill-var="accent"/>
        <circle cx="64" cy="21" r="4" fill="#ffffff" stroke="#7f1d1d" stroke-width="1.2"/>
      </g>
      <g id="hat_cap" display="none">
        <path id="hat_cap_dome" d="M 49 35 C 50 24 78 24 79 35 Z" fill="#ef4444" stroke="#7f1d1d" stroke-width="1.5" anim:fill-var="accent"/>
        <rect id="hat_cap_brim" x="62" y="32" width="22" height="5" rx="2.5" fill="#1e293b"/>
      </g>
      <g id="hat_crown" display="none">
        <polygon points="52,33 54,21 60,28 64,19 68,28 74,21 76,33" fill="#facc15" stroke="#854d0e" stroke-width="1.5"/>
      </g>
    </g>

    <g id="leg_r_upper_art" anim:bone="leg_r_upper">
      <rect x="66" y="82" width="10" height="20" rx="5" fill="#1e293b"/>
    </g>
    <g id="leg_r_lower_art" anim:bone="leg_r_lower">
      <rect x="68" y="99" width="10" height="16" rx="4" fill="#334155"/>
      <rect x="67" y="111" width="15" height="6" rx="3" fill="#0f172a"/>
    </g>

    <g id="arm_r_upper_art" anim:bone="arm_r_upper">
      <rect x="74" y="59" width="10" height="18" rx="5" fill="#3b82f6" stroke="#1e3a8a" stroke-width="1.4" anim:fill-var="primary"/>
    </g>
    <g id="arm_r_lower_art" anim:bone="arm_r_lower">
      <rect x="81" y="73" width="9" height="15" rx="4" fill="#fde68a" stroke="#92400e" stroke-width="1.2" anim:fill-var="skin"/>
      <circle id="prop_orb" cx="92" cy="86" r="6" fill="#38bdf8" stroke="#0369a1" stroke-width="1.5" display="none"/>
    </g>
  </g>
</svg>)SVG";
  return kRigSvg;
}

}  // namespace donner::engine
